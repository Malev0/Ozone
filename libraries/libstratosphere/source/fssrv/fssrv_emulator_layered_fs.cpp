/*
 * Copyright (c) Atmosphère-NX
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
#include <stratosphere.hpp>
#include <stratosphere/fssrv/fssrv_emulator_content_source.hpp>
#include "fssrv_emulator_layered_fs.hpp"
#include "kaihen/allocator.hpp"
#include "kaihen/codefs_view.hpp"
#include "kaihen/program_id.hpp"
#include "kaihen/romfs_compose.hpp"
#include "kaihen/romfs_image.hpp"
#include "kaihen/romfs_list.hpp"

namespace ams::fssrv::emu {

    namespace {

        constexpr const char ConfigPath[]          = "/kaihen/config/kaihen.ini";
        constexpr const char StatusDirectoryPath[] = "/kaihen/layeredfs";
        constexpr const char StatusPath[]          = "/kaihen/layeredfs/status.txt";

        void Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

        void Log(const char *fmt, ...) {
            char buf[0x200];
            std::va_list vl;
            va_start(vl, fmt);
            const int len = util::TVSNPrintf(buf, sizeof(buf), fmt, vl);
            va_end(vl);
            static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
        }

        using FileSystemPointer = std::shared_ptr<fs::fsa::IFileSystem>;

        Result OpenSdCard(FileSystemPointer *out) {
            auto *source = GetContentSource();
            R_UNLESS(source != nullptr, fs::ResultSdCardAccessFailed());
            R_RETURN(source->OpenSdCardFileSystem(out));
        }

        /* A path made from a folder and, when given, a name below it that starts with a slash. */
        Result MakePath(fs::Path *out, const char *folder, const char *name = "") {
            R_TRY(out->InitializeWithFormat("%s%s", folder, name));
            R_RETURN(out->Normalize(fs::PathFlags{}));
        }

        Result OpenSdFile(std::unique_ptr<fs::fsa::IFile> *out, fs::fsa::IFileSystem &sd, const char *folder, const char *name = "") {
            fs::Path path;
            R_TRY(MakePath(std::addressof(path), folder, name));
            R_RETURN(sd.OpenFile(out, path, fs::OpenMode_Read));
        }

        bool GetSdEntryType(fs::DirectoryEntryType *out, fs::fsa::IFileSystem &sd, const char *folder, const char *name = "") {
            fs::Path path;
            return R_SUCCEEDED(MakePath(std::addressof(path), folder, name)) && R_SUCCEEDED(sd.GetEntryType(out, path));
        }

        /* The folder of a game's mods: its program id with the last three digits cleared. */
        constexpr size_t ContentsPathSize = 0x40;

        void MakeContentsPath(char (&out)[ContentsPathSize], ncm::ProgramId program_id) {
            util::TSNPrintf(out, sizeof(out), "/kaihen/contents/%016lx", program_id.value & ~UINT64_C(0xFFF));
        }

        /* kaihen.ini. It is read when a game starts, so a change applies to the next launch. */
        struct Config {
            bool layered_fs_enabled = true;
        };

        int ConfigHandler(void *user, const char *section, const char *name, const char *value) {
            auto *config = static_cast<Config *>(user);
            if (std::strcmp(section, "layeredfs") == 0 && std::strcmp(name, "enabled") == 0) {
                if (std::strcmp(value, "0") == 0) {
                    config->layered_fs_enabled = false;
                } else if (std::strcmp(value, "1") == 0) {
                    config->layered_fs_enabled = true;
                }
            }
            return 1;
        }

        Config ReadConfig(fs::fsa::IFileSystem &sd) {
            Config config;
            std::unique_ptr<fs::fsa::IFile> file;
            if (R_SUCCEEDED(OpenSdFile(std::addressof(file), sd, ConfigPath))) {
                util::ini::ParseFile(file.get(), std::addressof(config), ConfigHandler);
            }
            return config;
        }

        void WriteStatus(fs::fsa::IFileSystem &sd, const char *text) {
            const auto write = [&]() -> Result {
                fs::Path path;
                R_TRY(MakePath(std::addressof(path), StatusDirectoryPath));
                static_cast<void>(sd.CreateDirectory(path));
                R_TRY(MakePath(std::addressof(path), StatusPath));
                static_cast<void>(sd.DeleteFile(path));

                const s64 size = std::strlen(text);
                R_TRY(sd.CreateFile(path, size));
                std::unique_ptr<fs::fsa::IFile> file;
                R_TRY(sd.OpenFile(std::addressof(file), path, fs::OpenMode_Write));
                R_RETURN(file->Write(0, text, size, fs::WriteOption::Flush));
            };
            if (const Result res = write(); R_FAILED(res)) {
                Log("[fs] LayeredFS: could not write status.txt (%x)\n", res.GetValue());
            }
        }

        /* A growing list of paths, each with its file's size and an offset. */
        class Catalog {
            NON_COPYABLE(Catalog);
            NON_MOVEABLE(Catalog);
            private:
                struct Entry {
                    size_t path;
                    u64 size;
                    u64 offset;
                };
            private:
                Entry *m_entries      = nullptr;
                size_t m_count        = 0;
                size_t m_capacity     = 0;
                char *m_paths         = nullptr;
                size_t m_paths_size   = 0;
                size_t m_paths_capacity = 0;
            private:
                template<typename T>
                static bool Reserve(T **array, size_t *capacity, size_t used, size_t needed, size_t initial) {
                    if (needed <= *capacity) {
                        return true;
                    }
                    size_t new_capacity = std::max(*capacity, initial);
                    while (new_capacity < needed) {
                        new_capacity *= 2;
                    }
                    auto *grown = static_cast<T *>(LayeredFs::allocate(new_capacity * sizeof(T)));
                    if (grown == nullptr) {
                        return false;
                    }
                    if (used > 0) {
                        std::memcpy(grown, *array, used * sizeof(T));
                    }
                    LayeredFs::release(*array);
                    *array    = grown;
                    *capacity = new_capacity;
                    return true;
                }
            public:
                Catalog() = default;
                ~Catalog() {
                    LayeredFs::release(m_entries);
                    LayeredFs::release(m_paths);
                }

                /* folder and name are joined by a slash when there is a name. */
                bool Add(const char *folder, const char *name, u64 size, u64 offset) {
                    const size_t folder_len = std::strlen(folder);
                    const size_t name_len   = name != nullptr ? std::strlen(name) + 1 : 0;
                    const size_t length     = folder_len + name_len + 1;
                    if (length > fs::EntryNameLengthMax ||
                        !Reserve(std::addressof(m_entries), std::addressof(m_capacity), m_count, m_count + 1, 64) ||
                        !Reserve(std::addressof(m_paths), std::addressof(m_paths_capacity), m_paths_size, m_paths_size + length, 4_KB)) {
                        return false;
                    }

                    char *path = m_paths + m_paths_size;
                    std::memcpy(path, folder, folder_len);
                    if (name != nullptr) {
                        path[folder_len] = '/';
                        std::memcpy(path + folder_len + 1, name, name_len - 1);
                    }
                    path[length - 1] = 0;
                    m_entries[m_count++] = { m_paths_size, size, offset };
                    m_paths_size += length;
                    return true;
                }

                size_t GetCount() const { return m_count; }
                const char *GetPath(size_t i) const { return m_paths + m_entries[i].path; }
                u64 GetSize(size_t i) const { return m_entries[i].size; }
                u64 GetOffset(size_t i) const { return m_entries[i].offset; }
        };

        Result ScanTree(Catalog *out, fs::fsa::IFileSystem &sd, const char *root) {
            auto entry = std::unique_ptr<fs::DirectoryEntry>(new (std::nothrow) fs::DirectoryEntry);
            R_UNLESS(entry != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

            /* The folders found so far; the root is the empty path. */
            Catalog folders;
            R_UNLESS(folders.Add("", nullptr, 0, 0), fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

            for (size_t i = 0; i < folders.GetCount(); ++i) {
                /* The list's memory may move as it grows. */
                char folder[fs::EntryNameLengthMax + 1];
                util::Strlcpy(folder, folders.GetPath(i), sizeof(folder));

                fs::Path path;
                R_TRY(MakePath(std::addressof(path), root, folder));
                std::unique_ptr<fs::fsa::IDirectory> directory;
                R_TRY(sd.OpenDirectory(std::addressof(directory), path, fs::OpenDirectoryMode_All));

                while (true) {
                    s64 count = 0;
                    R_TRY(directory->Read(std::addressof(count), entry.get(), 1));
                    if (count == 0) {
                        break;
                    }
                    auto &list = entry->type == fs::DirectoryEntryType_Directory ? folders : *out;
                    R_UNLESS(list.Add(folder, entry->name, entry->file_size, 0), fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                }
            }
            R_SUCCEED();
        }

        /* A RomFS image on the SD card: one file, or a folder of parts. */
        class ImageStorage : public fs::IStorage, public fs::impl::Newable {
            private:
                LayeredFs::RomfsImageLayout m_layout;
                std::unique_ptr<fs::fsa::IFile> m_parts[LayeredFs::MaxRomfsImageParts];
            private:
                static int ReadPart(void *context, size_t part, u64 part_offset, void *output, size_t size) {
                    size_t read = 0;
                    const Result res = static_cast<ImageStorage *>(context)->m_parts[part]->Read(std::addressof(read), part_offset, output, size, fs::ReadOption::None);
                    return R_SUCCEEDED(res) && read == size ? 0 : 1;
                }
            public:
                Result Initialize(fs::fsa::IFileSystem &sd, const char *path, bool in_parts) {
                    s64 size;
                    if (!in_parts) {
                        R_TRY(OpenSdFile(m_parts, sd, path));
                        R_TRY(m_parts[0]->GetSize(std::addressof(size)));
                        R_UNLESS(LayeredFs::setRomfsImageFile(std::addressof(m_layout), size), fs::ResultInvalidSize());
                    } else {
                        for (size_t i = 0; i < LayeredFs::MaxRomfsImageParts; ++i) {
                            char name[LayeredFs::RomfsImagePartNameSize];
                            AMS_ABORT_UNLESS(LayeredFs::formatRomfsImagePartName(i, name));
                            R_TRY_CATCH(OpenSdFile(m_parts + i, sd, path, name)) {
                                R_CATCH(fs::ResultPathNotFound) { break; }
                            } R_END_TRY_CATCH;
                            R_TRY(m_parts[i]->GetSize(std::addressof(size)));
                            R_UNLESS(LayeredFs::addRomfsImagePart(std::addressof(m_layout), size), fs::ResultInvalidSize());
                        }
                        R_UNLESS(m_layout.part_count > 0, fs::ResultPathNotFound());
                    }

                    /* A file that is no RomFS, or that lost its end, is refused. */
                    u8 header[LayeredFs::RomfsHeaderSize];
                    R_TRY(this->Read(0, header, sizeof(header)));
                    R_UNLESS(LayeredFs::romfsHeaderFits(header, m_layout.size), fs::ResultDataCorrupted());
                    R_SUCCEED();
                }

                size_t GetPartCount() const { return m_layout.part_count; }

                virtual Result Read(s64 offset, void *buffer, size_t size) override {
                    R_TRY(IStorage::CheckAccessRange(offset, size, m_layout.size));
                    R_UNLESS(LayeredFs::readRomfsImage(m_layout, ReadPart, this, offset, buffer, size) == 0, fs::ResultDataCorrupted());
                    R_SUCCEED();
                }

                virtual Result GetSize(s64 *out) override {
                    *out = m_layout.size;
                    R_SUCCEED();
                }

                virtual Result Write(s64, const void *, size_t) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result SetSize(s64) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result Flush() override { R_SUCCEED(); }
                virtual Result OperateRange(void *, size_t, fs::OperationId, s64, s64, const void *, size_t) override { R_SUCCEED(); }
        };

        /* Reads a RomFS for the composer. Each lookup makes several small reads of the same tables, so */
        /* a few blocks are kept.                                                                      */
        class CachedReader {
            NON_COPYABLE(CachedReader);
            NON_MOVEABLE(CachedReader);
            private:
                static constexpr size_t BlockSize  = 32_KB;
                static constexpr size_t BlockCount = 16;
            private:
                fs::IStorage &m_storage;
                s64 m_size;
                u8 *m_blocks;
                s64 m_starts[BlockCount];
                u64 m_last_use[BlockCount];
                u64 m_clock;
            private:
                static int ReadImpl(void *context, u64 offset, void *output, size_t size) {
                    return static_cast<CachedReader *>(context)->Read(offset, output, size);
                }

                const u8 *GetBlock(s64 start) {
                    size_t victim = 0;
                    for (size_t i = 0; i < BlockCount; ++i) {
                        if (m_starts[i] == start) {
                            m_last_use[i] = ++m_clock;
                            return m_blocks + i * BlockSize;
                        }
                        if (m_last_use[i] < m_last_use[victim]) {
                            victim = i;
                        }
                    }
                    u8 *block = m_blocks + victim * BlockSize;
                    m_starts[victim] = -1;
                    if (R_FAILED(m_storage.Read(start, block, std::min<s64>(BlockSize, m_size - start)))) {
                        return nullptr;
                    }
                    m_starts[victim]   = start;
                    m_last_use[victim] = ++m_clock;
                    return block;
                }

                int Read(u64 offset, void *output, size_t size) {
                    if (offset > static_cast<u64>(m_size) || size > static_cast<u64>(m_size) - offset) {
                        return 1;
                    }
                    if (size >= BlockSize) {
                        return R_SUCCEEDED(m_storage.Read(offset, output, size)) ? 0 : 1;
                    }
                    u8 *dst = static_cast<u8 *>(output);
                    while (size > 0) {
                        const size_t within = offset % BlockSize;
                        const u8 *block = this->GetBlock(offset - within);
                        if (block == nullptr) {
                            return 1;
                        }
                        const size_t cur = std::min(size, BlockSize - within);
                        std::memcpy(dst, block + within, cur);
                        dst    += cur;
                        offset += cur;
                        size   -= cur;
                    }
                    return 0;
                }
            public:
                explicit CachedReader(fs::IStorage &storage) : m_storage(storage), m_size(0), m_blocks(static_cast<u8 *>(LayeredFs::allocate(BlockSize * BlockCount))), m_last_use(), m_clock(0) {
                    std::fill(std::begin(m_starts), std::end(m_starts), -1);
                }
                ~CachedReader() { LayeredFs::release(m_blocks); }

                Result Initialize() {
                    R_UNLESS(m_blocks != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                    R_RETURN(m_storage.GetSize(std::addressof(m_size)));
                }

                RomfsReader GetReader() { return { this, static_cast<u64>(m_size), ReadImpl }; }
        };

        /* What the mods of one game make of its RomFS. It is made when the game first opens its data */
        /* and shared by every storage that is opened while one of them lives.                       */
        class DataView : public fs::impl::Newable {
            private:
                static constexpr size_t OpenFileCount = 8;

                struct OpenFile {
                    u64 object = 0;
                    u64 last_use = 0;
                    std::unique_ptr<fs::fsa::IFile> file;
                };
            private:
                FileSystemPointer m_sd;
                char m_romfs_path[ContentsPathSize + 0x10];
                Catalog m_loose;
                Catalog m_image_files;
                std::shared_ptr<ImageStorage> m_image;
                bool m_replaces;
                LayeredFs::RomfsComposition m_composition;
                os::SdkMutex m_mutex;
                OpenFile m_open_files[OpenFileCount];
                u64 m_clock;
            private:
                /* The composer names a loose file by its index plus one, and the image by this. */
                u64 GetImageObject() const { return m_loose.GetCount() + 1; }

                static bool AddImageFile(void *context, const char *path, u64 data_offset, u64 size) {
                    return static_cast<Catalog *>(context)->Add(path, nullptr, size, data_offset);
                }

                Result ReadLooseFile(u64 object, s64 offset, void *buffer, size_t size) {
                    std::scoped_lock lk(m_mutex);

                    OpenFile *slot = std::addressof(m_open_files[0]);
                    for (auto &cur : m_open_files) {
                        if (cur.object == object) {
                            slot = std::addressof(cur);
                            break;
                        }
                        if (cur.last_use < slot->last_use) {
                            slot = std::addressof(cur);
                        }
                    }
                    if (slot->object != object) {
                        slot->object = 0;
                        slot->file.reset();
                        R_TRY(OpenSdFile(std::addressof(slot->file), *m_sd, m_romfs_path, m_loose.GetPath(object - 1)));
                        slot->object = object;
                    }
                    slot->last_use = ++m_clock;

                    /* A file that became shorter since the game started cannot be served. */
                    size_t read = 0;
                    R_TRY(slot->file->Read(std::addressof(read), offset, buffer, size, fs::ReadOption::None));
                    R_UNLESS(read == size, fs::ResultDataCorrupted());
                    R_SUCCEED();
                }

                Result Compose(fs::IStorage &base) {
                    /* The image's files are inputs like the loose ones, unless the image is the base. */
                    if (m_image != nullptr && !m_replaces) {
                        CachedReader reader(*m_image);
                        R_TRY(reader.Initialize());
                        const auto listed = LayeredFs::listRomfsFiles(reader.GetReader(), AddImageFile, std::addressof(m_image_files));
                        R_UNLESS(listed.status == LayeredFs::RomfsListStatus::Success, fs::ResultDataCorrupted());
                    }

                    const size_t loose_count = m_loose.GetCount();
                    const size_t max_count   = loose_count + m_image_files.GetCount();
                    if (max_count == 0) {
                        R_SUCCEED();
                    }

                    auto *inputs = static_cast<LayeredFs::ComposeInput *>(LayeredFs::allocateZeroed(max_count, sizeof(LayeredFs::ComposeInput)));
                    ON_SCOPE_EXIT { LayeredFs::release(inputs); };
                    R_UNLESS(inputs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

                    /* Loose files, sorted, then each image file that no loose file shadows. */
                    const auto less = [](const LayeredFs::ComposeInput &input, const char *path) { return std::strcmp(input.path, path) < 0; };
                    size_t count = 0;
                    for (size_t i = 0; i < loose_count; ++i) {
                        inputs[count++] = { m_loose.GetPath(i), m_loose.GetSize(i), m_loose.GetSize(i) != 0 ? i + 1 : 0, 0 };
                    }
                    std::sort(inputs, inputs + loose_count, [&](const auto &lhs, const auto &rhs) { return less(lhs, rhs.path); });
                    for (size_t i = 0; i < m_image_files.GetCount(); ++i) {
                        const char *path  = m_image_files.GetPath(i);
                        const auto *found = std::lower_bound(inputs, inputs + loose_count, path, less);
                        if (found != inputs + loose_count && std::strcmp(found->path, path) == 0) {
                            continue;
                        }
                        const u64 size = m_image_files.GetSize(i);
                        inputs[count++] = { path, size, size != 0 ? this->GetImageObject() : 0, m_image_files.GetOffset(i) };
                    }

                    CachedReader reader(base);
                    R_TRY(reader.Initialize());
                    const auto composed = m_composition.compose(reader.GetReader(), inputs, count);
                    if (composed.status != LayeredFs::ComposeStatus::Ready) {
                        Log("[fs] LayeredFS: composing failed: status %d, reader %d, file %s\n", static_cast<int>(composed.status), composed.reader_result, composed.input_index < count ? inputs[composed.input_index].path : "-");
                    }
                    R_UNLESS(composed.status != LayeredFs::ComposeStatus::NoMemory, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                    R_UNLESS(composed.status == LayeredFs::ComposeStatus::Ready,    fs::ResultDataCorrupted());
                    R_SUCCEED();
                }
            public:
                DataView() : m_sd(), m_romfs_path(), m_loose(), m_image_files(), m_image(), m_replaces(false), m_composition(), m_mutex(), m_open_files(), m_clock(0) { /* ... */ }

                Result Initialize(FileSystemPointer sd, const char *contents_path, fs::IStorage &base) {
                    m_sd = std::move(sd);
                    util::TSNPrintf(m_romfs_path, sizeof(m_romfs_path), "%s/romfs", contents_path);

                    fs::DirectoryEntryType type;
                    if (GetSdEntryType(std::addressof(type), *m_sd, m_romfs_path) && type == fs::DirectoryEntryType_Directory) {
                        R_TRY(ScanTree(std::addressof(m_loose), *m_sd, m_romfs_path));
                    }

                    char image_path[ContentsPathSize + 0x10];
                    util::TSNPrintf(image_path, sizeof(image_path), "%s/romfs.bin", contents_path);
                    if (GetSdEntryType(std::addressof(type), *m_sd, image_path)) {
                        m_image = fssystem::AllocateShared<ImageStorage>();
                        R_UNLESS(m_image != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                        R_TRY(m_image->Initialize(*m_sd, image_path, type == fs::DirectoryEntryType_Directory));
                        m_replaces = GetSdEntryType(std::addressof(type), *m_sd, contents_path, "/romfs.replace") && type == fs::DirectoryEntryType_File;
                    }

                    if (m_replaces) {
                        R_RETURN(this->Compose(*m_image));
                    } else {
                        R_RETURN(this->Compose(base));
                    }
                }

                bool IsEmpty() const { return m_composition.rangeCount() == 0 && !m_replaces; }

                size_t GetLooseFileCount() const { return m_loose.GetCount(); }

                void FormatStatus(char *dst, size_t size, const char *contents_path) const {
                    char image[0x40] = "";
                    if (m_image != nullptr && m_image->GetPartCount() > 0) {
                        util::TSNPrintf(image, sizeof(image), ", romfs.bin in %zu part%s", m_image->GetPartCount(), m_image->GetPartCount() == 1 ? "" : "s");
                    } else if (m_image != nullptr) {
                        util::TSNPrintf(image, sizeof(image), ", romfs.bin");
                    }
                    util::TSNPrintf(dst, size, "LayeredFS: on\nLast game: mods read from sdmc:%s/ (%zu loose RomFS files%s%s)\n", contents_path, m_loose.GetCount(), image, m_replaces ? ", replacing the game's RomFS" : "");
                }

                Result GetSize(s64 *out, fs::IStorage &base) {
                    if (m_composition.rangeCount() != 0) {
                        *out = m_composition.virtualSize();
                        R_SUCCEED();
                    }
                    R_RETURN((m_replaces ? static_cast<fs::IStorage &>(*m_image) : base).GetSize(out));
                }

                Result Read(fs::IStorage &game_base, s64 offset, void *buffer, size_t size) {
                    s64 view_size;
                    R_TRY(this->GetSize(std::addressof(view_size), game_base));
                    R_TRY(fs::IStorage::CheckAccessRange(offset, size, view_size));

                    fs::IStorage &base = m_replaces ? static_cast<fs::IStorage &>(*m_image) : game_base;
                    const auto *begin  = std::as_const(m_composition).ranges();
                    const auto *end    = begin + m_composition.rangeCount();
                    const auto *range  = std::partition_point(begin, end, [&](const auto &r) { return r.offset + r.size <= static_cast<u64>(offset); });

                    u8 *dst = static_cast<u8 *>(buffer);
                    while (size > 0) {
                        /* Up to the next range, the base is read at the same offset. */
                        if (range == end || static_cast<u64>(offset) < range->offset) {
                            const size_t cur = range == end ? size : std::min<u64>(size, range->offset - offset);
                            R_TRY(base.Read(offset, dst, cur));
                            dst    += cur;
                            offset += cur;
                            size   -= cur;
                            continue;
                        }

                        const u64 within = offset - range->offset;
                        const size_t cur = std::min<u64>(size, range->size - within);
                        if (range->bytes != nullptr) {
                            std::memcpy(dst, range->bytes + within, cur);
                        } else if (range->file_object == 0) {
                            R_TRY(base.Read(range->original_offset + within, dst, cur));
                        } else if (range->file_object == this->GetImageObject()) {
                            R_TRY(m_image->Read(range->file_offset + within, dst, cur));
                        } else {
                            R_TRY(this->ReadLooseFile(range->file_object, range->file_offset + within, dst, cur));
                        }
                        dst    += cur;
                        offset += cur;
                        size   -= cur;
                        ++range;
                    }
                    R_SUCCEED();
                }
        };

        class LayeredDataStorage : public fs::IStorage, public fs::impl::Newable {
            private:
                std::shared_ptr<fs::IStorage> m_base;
                std::shared_ptr<DataView> m_view;
            public:
                LayeredDataStorage(std::shared_ptr<fs::IStorage> base, std::shared_ptr<DataView> view) : m_base(std::move(base)), m_view(std::move(view)) { /* ... */ }

                virtual Result Read(s64 offset, void *buffer, size_t size) override {
                    R_SUCCEED_IF(size == 0);
                    R_UNLESS(buffer != nullptr, fs::ResultNullptrArgument());
                    R_RETURN(m_view->Read(*m_base, offset, buffer, size));
                }

                virtual Result GetSize(s64 *out) override { R_RETURN(m_view->GetSize(out, *m_base)); }
                virtual Result Write(s64, const void *, size_t) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result SetSize(s64) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result Flush() override { R_SUCCEED(); }

                virtual Result OperateRange(void *dst, size_t dst_size, fs::OperationId op_id, s64 offset, s64 size, const void *src, size_t src_size) override {
                    AMS_UNUSED(offset, size, src, src_size);
                    switch (op_id) {
                        case fs::OperationId::Invalidate:
                            R_SUCCEED();
                        case fs::OperationId::QueryRange:
                            /* Its ranges have several sources, so there is nothing to say about them. */
                            R_UNLESS(dst != nullptr, fs::ResultNullptrArgument());
                            std::memset(dst, 0, dst_size);
                            R_SUCCEED();
                        default:
                            R_THROW(fs::ResultUnsupportedOperation());
                    }
                }
        };

        /* The running game's view. */
        constinit os::SdkMutex g_view_mutex;
        constinit u64 g_view_program_id = 0;
        constinit std::weak_ptr<DataView> g_view;

        /* The ExeFS side. The loader opens files by name; it never lists them. */
        constexpr size_t CodeFilesMax = 64;

        struct CodeFileList {
            fs::DirectoryEntry entries[CodeFilesMax];
            size_t count;

            Result Load(fs::fsa::IFileSystem &fs, const char *folder) {
                count = 0;
                fs::Path path;
                R_TRY(MakePath(std::addressof(path), folder));
                std::unique_ptr<fs::fsa::IDirectory> directory;
                R_TRY(fs.OpenDirectory(std::addressof(directory), path, fs::OpenDirectoryMode_File));
                s64 read = 0;
                R_TRY(directory->Read(std::addressof(read), entries, CodeFilesMax));
                count = read;
                R_SUCCEED();
            }
        };

        class LayeredCodeFileSystem : public fs::fsa::IFileSystem, public fs::impl::Newable {
            private:
                FileSystemPointer m_native;
                FileSystemPointer m_sd;
                FileSystemPointer m_package;
                char m_exefs_path[ContentsPathSize + 0x10];
                CodeFileList m_native_files;
                CodeFileList m_loose_files;
                CodeFileList m_package_files;
                /* The loose files that are not stubs, as the view numbers them. */
                LayeredFs::CodeFsFileSpec m_loose_specs[CodeFilesMax];
                LayeredFs::CodeFsViewEntry m_view[CodeFilesMax];
                size_t m_view_count;
            private:
                struct PolicyLayout {
                    u32 acid_offset, acid_size, aci_offset, aci_size;
                };

                static Result ReadPolicy(std::unique_ptr<u8[]> *out, PolicyLayout *out_layout, fs::fsa::IFile &file) {
                    constexpr s64 PolicySizeMax = 0x4000;
                    s64 size;
                    R_TRY(file.GetSize(std::addressof(size)));
                    R_UNLESS(0x80 <= size && size <= PolicySizeMax, fs::ResultInvalidSize());
                    auto data = std::unique_ptr<u8[]>(new (std::nothrow) u8[size]);
                    R_UNLESS(data != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                    size_t read = 0;
                    R_TRY(file.Read(std::addressof(read), 0, data.get(), size, fs::ReadOption::None));
                    R_UNLESS(read == static_cast<size_t>(size) && std::memcmp(data.get(), "META", 4) == 0, fs::ResultDataCorrupted());

                    u32 fields[4];
                    std::memcpy(fields, data.get() + 0x70, sizeof(fields));
                    *out_layout = { .acid_offset = fields[2], .acid_size = fields[3], .aci_offset = fields[0], .aci_size = fields[1] };
                    const auto fits = [&](u32 ofs, u32 len) { return ofs >= 0x80 && len > 0 && ofs <= size && len <= size - ofs; };
                    R_UNLESS(fits(out_layout->acid_offset, out_layout->acid_size) && fits(out_layout->aci_offset, out_layout->aci_size), fs::ResultDataCorrupted());
                    *out = std::move(data);
                    R_SUCCEED();
                }

                /* Whether the mod's main.npdm has the ACID and ACI0 of the game's own. */
                bool HasLoosePolicy() {
                    const auto compare = [&]() -> Result {
                        fs::Path path;
                        R_TRY(MakePath(std::addressof(path), "/main.npdm"));
                        std::unique_ptr<fs::fsa::IFile> own, mod;
                        R_TRY(m_native->OpenFile(std::addressof(own), path, fs::OpenMode_Read));
                        R_TRY(OpenSdFile(std::addressof(mod), *m_sd, m_exefs_path, "/main.npdm"));

                        std::unique_ptr<u8[]> own_data, mod_data;
                        PolicyLayout own_layout, mod_layout;
                        R_TRY(ReadPolicy(std::addressof(own_data), std::addressof(own_layout), *own));
                        R_TRY(ReadPolicy(std::addressof(mod_data), std::addressof(mod_layout), *mod));
                        const bool same = own_layout.acid_size == mod_layout.acid_size && own_layout.aci_size == mod_layout.aci_size &&
                                          std::memcmp(own_data.get() + own_layout.acid_offset, mod_data.get() + mod_layout.acid_offset, own_layout.acid_size) == 0 &&
                                          std::memcmp(own_data.get() + own_layout.aci_offset, mod_data.get() + mod_layout.aci_offset, own_layout.aci_size) == 0;
                        R_UNLESS(same, fs::ResultDataCorrupted());
                        R_SUCCEED();
                    };
                    return R_SUCCEEDED(compare());
                }

                Result OpenPackage(const char *path) {
                    std::unique_ptr<fs::fsa::IFile> file;
                    R_TRY(OpenSdFile(std::addressof(file), *m_sd, path));
                    std::shared_ptr<fs::IStorage> storage = fssystem::AllocateShared<fs::FileStorage>(std::move(file));
                    R_UNLESS(storage != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                    auto package = fssystem::AllocateShared<fssystem::PartitionFileSystem>();
                    R_UNLESS(package != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                    R_TRY(package->Initialize(std::move(storage)));
                    m_package = std::move(package);
                    R_RETURN(m_package_files.Load(*m_package, "/"));
                }

                static void MakeSpecs(LayeredFs::CodeFsFileSpec *out, const CodeFileList &list) {
                    for (size_t i = 0; i < list.count; ++i) {
                        out[i] = { list.entries[i].name, static_cast<u64>(list.entries[i].file_size) };
                    }
                }
            public:
                LayeredCodeFileSystem() : m_exefs_path(), m_view_count(0) {
                    m_native_files.count  = 0;
                    m_loose_files.count   = 0;
                    m_package_files.count = 0;
                }

                /* False in *out_modded when the game has no code mods. */
                Result Initialize(bool *out_modded, FileSystemPointer native, FileSystemPointer sd, const char *contents_path) {
                    m_native = std::move(native);
                    m_sd     = std::move(sd);
                    util::TSNPrintf(m_exefs_path, sizeof(m_exefs_path), "%s/exefs", contents_path);

                    fs::DirectoryEntryType type;
                    if (GetSdEntryType(std::addressof(type), *m_sd, m_exefs_path) && type == fs::DirectoryEntryType_Directory) {
                        R_TRY(m_loose_files.Load(*m_sd, m_exefs_path));
                    }
                    char package_path[ContentsPathSize + 0x10];
                    util::TSNPrintf(package_path, sizeof(package_path), "%s/exefs.nsp", contents_path);
                    const bool has_package = GetSdEntryType(std::addressof(type), *m_sd, package_path) && type == fs::DirectoryEntryType_File;
                    if (has_package) {
                        R_TRY(this->OpenPackage(package_path));
                    }

                    *out_modded = has_package || m_loose_files.count > 0;
                    if (!*out_modded) {
                        R_SUCCEED();
                    }

                    R_TRY(m_native_files.Load(*m_native, "/"));

                    /* "<name>.stub" hides <name>. */
                    constexpr const char StubSuffix[] = ".stub";
                    constexpr size_t StubSuffixLength = sizeof(StubSuffix) - 1;
                    const char *stubs[CodeFilesMax];
                    size_t stub_count = 0, loose_count = 0;
                    for (size_t i = 0; i < m_loose_files.count; ++i) {
                        auto &entry = m_loose_files.entries[i];
                        const size_t len = std::strlen(entry.name);
                        if (len > StubSuffixLength && std::strcmp(entry.name + len - StubSuffixLength, StubSuffix) == 0) {
                            entry.name[len - StubSuffixLength] = 0;
                            stubs[stub_count++] = entry.name;
                        } else {
                            m_loose_specs[loose_count++] = { entry.name, static_cast<u64>(entry.file_size) };
                        }
                    }

                    LayeredFs::CodeFsFileSpec native_specs[CodeFilesMax], package_specs[CodeFilesMax];
                    MakeSpecs(native_specs, m_native_files);
                    MakeSpecs(package_specs, m_package_files);

                    const LayeredFs::CodeFsViewSources sources = {
                        .native        = native_specs,
                        .native_count  = m_native_files.count,
                        .package       = package_specs,
                        .package_count = m_package_files.count,
                        .has_package   = has_package,
                        .loose         = m_loose_specs,
                        .loose_count   = loose_count,
                        .stubs         = stubs,
                        .stub_count    = stub_count,
                        .loose_policy  = this->HasLoosePolicy(),
                    };
                    const auto result = LayeredFs::buildCodeFsView(sources, m_view, CodeFilesMax, std::addressof(m_view_count));
                    if (result != LayeredFs::CodeFsViewResult::Success) {
                        Log("[fs] LayeredFS: the code files do not make a program (%d)\n", static_cast<int>(result));
                        R_THROW(fs::ResultDataCorrupted());
                    }
                    for (size_t i = 0; i < m_view_count; ++i) {
                        if (m_view[i].source != LayeredFs::CodeFsSource::Native) {
                            Log("[fs] LayeredFS: %s from the mod's %s\n", m_view[i].name, m_view[i].source == LayeredFs::CodeFsSource::Package ? "exefs.nsp" : "exefs");
                        }
                    }
                    R_SUCCEED();
                }
            private:
                virtual Result DoOpenFile(std::unique_ptr<fs::fsa::IFile> *out_file, const fs::Path &path, fs::OpenMode mode) override {
                    R_UNLESS(mode == fs::OpenMode_Read, fs::ResultInvalidOpenMode());
                    const auto *entry = LayeredFs::findCodeFsViewEntry(m_view, m_view_count, path.GetString());
                    R_UNLESS(entry != nullptr, fs::ResultPathNotFound());

                    fs::Path source_path;
                    switch (entry->source) {
                        case LayeredFs::CodeFsSource::Native:
                            R_RETURN(m_native->OpenFile(out_file, path, mode));
                        case LayeredFs::CodeFsSource::Loose:
                            R_TRY(source_path.InitializeWithFormat("%s/%s", m_exefs_path, m_loose_specs[entry->source_index].name));
                            R_TRY(source_path.Normalize(fs::PathFlags{}));
                            R_RETURN(m_sd->OpenFile(out_file, source_path, mode));
                        case LayeredFs::CodeFsSource::Package:
                            R_TRY(MakePath(std::addressof(source_path), "/", m_package_files.entries[entry->source_index].name));
                            R_RETURN(m_package->OpenFile(out_file, source_path, mode));
                        default:
                            R_THROW(fs::ResultPathNotFound());
                    }
                }

                virtual Result DoGetEntryType(fs::DirectoryEntryType *out, const fs::Path &path) override {
                    R_UNLESS(LayeredFs::findCodeFsViewEntry(m_view, m_view_count, path.GetString()) != nullptr, fs::ResultPathNotFound());
                    *out = fs::DirectoryEntryType_File;
                    R_SUCCEED();
                }

                virtual Result DoOpenDirectory(std::unique_ptr<fs::fsa::IDirectory> *, const fs::Path &, fs::OpenDirectoryMode) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result DoCreateFile(const fs::Path &, s64, int) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result DoDeleteFile(const fs::Path &) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result DoCreateDirectory(const fs::Path &) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result DoDeleteDirectory(const fs::Path &) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result DoDeleteDirectoryRecursively(const fs::Path &) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result DoCleanDirectoryRecursively(const fs::Path &) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result DoRenameFile(const fs::Path &, const fs::Path &) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result DoRenameDirectory(const fs::Path &, const fs::Path &) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result DoCommit() override { R_SUCCEED(); }
        };

        Result ApplyDataModsImpl(std::shared_ptr<fs::IStorage> *storage, ncm::ProgramId program_id) {
            std::scoped_lock lk(g_view_mutex);

            auto view = g_view_program_id == program_id.value ? g_view.lock() : nullptr;
            if (view == nullptr) {
                FileSystemPointer sd;
                R_TRY(OpenSdCard(std::addressof(sd)));
                if (!ReadConfig(*sd).layered_fs_enabled) {
                    WriteStatus(*sd, "LayeredFS: off, because [layeredfs] enabled = 0 in sdmc:/kaihen/config/kaihen.ini.\n");
                    R_SUCCEED();
                }

                char contents_path[ContentsPathSize];
                MakeContentsPath(contents_path, program_id);

                view = fssystem::AllocateShared<DataView>();
                R_UNLESS(view != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

                const auto start = os::GetSystemTick();
                const Result res = view->Initialize(sd, contents_path, **storage);
                char status[0x180];
                if (R_SUCCEEDED(res)) {
                    view->FormatStatus(status, sizeof(status), contents_path);
                } else {
                    util::TSNPrintf(status, sizeof(status), "LayeredFS: on\nLast game: the mods in sdmc:%s/ could not be used (result 0x%x)\n", contents_path, res.GetValue());
                }
                WriteStatus(*sd, status);
                R_TRY(res);
                R_SUCCEED_IF(view->IsEmpty());

                Log("[fs] LayeredFS: %016lx: %zu loose files, laid over the RomFS in %ld ms\n", program_id.value, view->GetLooseFileCount(), (os::GetSystemTick() - start).ToTimeSpan().GetMilliSeconds());
                g_view            = view;
                g_view_program_id = program_id.value;
            }

            auto layered = fssystem::AllocateShared<LayeredDataStorage>(*storage, std::move(view));
            R_UNLESS(layered != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
            *storage = std::move(layered);
            R_SUCCEED();
        }

        Result ApplyCodeModsImpl(FileSystemPointer *fs, ncm::ProgramId program_id) {
            FileSystemPointer sd;
            R_TRY(OpenSdCard(std::addressof(sd)));
            R_SUCCEED_IF(!ReadConfig(*sd).layered_fs_enabled);

            char contents_path[ContentsPathSize];
            MakeContentsPath(contents_path, program_id);

            auto layered = fssystem::AllocateShared<LayeredCodeFileSystem>();
            R_UNLESS(layered != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
            bool modded = false;
            R_TRY(layered->Initialize(std::addressof(modded), *fs, std::move(sd), contents_path));
            if (modded) {
                *fs = std::move(layered);
            }
            R_SUCCEED();
        }

    }

    void ApplyDataMods(std::shared_ptr<fs::IStorage> *storage, ncm::ProgramId program_id) {
        if (!LayeredFs::isApplicationProgramId(program_id.value)) {
            return;
        }
        if (const Result res = ApplyDataModsImpl(storage, program_id); R_FAILED(res)) {
            Log("[fs] LayeredFS: %016lx runs without its RomFS mods (%x)\n", program_id.value, res.GetValue());
        }
    }

    void ApplyCodeMods(std::shared_ptr<fs::fsa::IFileSystem> *fs, ncm::ProgramId program_id) {
        if (!LayeredFs::isApplicationProgramId(program_id.value)) {
            return;
        }
        if (const Result res = ApplyCodeModsImpl(fs, program_id); R_FAILED(res)) {
            Log("[fs] LayeredFS: %016lx runs without its code mods (%x)\n", program_id.value, res.GetValue());
        }
    }

}
