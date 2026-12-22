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
#include "kaihen/codefs_ips.hpp"
#include "kaihen/codefs_mount.hpp"
#include "kaihen/config.hpp"
#include "kaihen/program_id.hpp"
#include "kaihen/romfs_compose.hpp"
#include "kaihen/romfs_image.hpp"
#include "kaihen/romfs_list.hpp"

namespace ams::fssrv::emu {

    namespace {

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

        /* kaihen.ini, by HEN's own parser. The defaults stand for a file that cannot be read. */
        void ReadConfig(KaihenConfig *out, fs::fsa::IFileSystem &sd) {
            *out = KaihenConfig{};
            const auto read_file = [&]() -> Result {
                std::unique_ptr<fs::fsa::IFile> file;
                R_TRY(OpenSdFile(std::addressof(file), sd, KaihenConfigPath));
                auto text = std::unique_ptr<char[]>(new (std::nothrow) char[KaihenConfigMaxSize]);
                R_UNLESS(text != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                size_t size = 0;
                R_TRY(file->Read(std::addressof(size), 0, text.get(), KaihenConfigMaxSize, fs::ReadOption::None));
                KaihenConfigProblems problems;
                parseKaihenConfig(text.get(), size, out, std::addressof(problems));
                R_SUCCEED();
            };
            static_cast<void>(read_file());
        }

        constinit std::atomic<bool> g_layered_fs_enabled = false;
        constinit os::SdkMutex g_config_mutex;
        KaihenConfig g_config;

        bool AttachesModule(ncm::ProgramId program_id) {
            std::scoped_lock lk(g_config_mutex);
            for (size_t i = 0; i < g_config.game_count; ++i) {
                if (g_config.games[i].program_id == program_id.value && g_config.games[i].has_attach) {
                    return g_config.games[i].attach;
                }
            }
            return g_config.modules_attach;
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

                void Describe(fssrv::sf::KaihenModSummary *out) const {
                    out->loose_files    = m_loose.GetCount();
                    out->has_image      = m_image != nullptr;
                    out->image_parts    = m_image != nullptr ? m_image->GetPartCount() : 0;
                    out->image_replaces = m_replaces;
                    out->input_files    = m_loose.GetCount() + m_image_files.GetCount();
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
        constinit fssrv::sf::KaihenModSummary g_mod_summary = {};
        constinit std::shared_ptr<fs::IStorage> g_kept_mods;

        Result ApplyDataModsImpl(std::shared_ptr<fs::IStorage> *storage, ncm::ProgramId program_id) {
            std::scoped_lock lk(g_view_mutex);

            auto view = g_view_program_id == program_id.value ? g_view.lock() : nullptr;
            if (view == nullptr) {
                FileSystemPointer sd;
                R_TRY(OpenSdCard(std::addressof(sd)));

                char contents_path[ContentsPathSize];
                MakeContentsPath(contents_path, program_id);

                view = fssystem::AllocateShared<DataView>();
                R_UNLESS(view != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

                const auto start = os::GetSystemTick();
                const Result res = view->Initialize(sd, contents_path, **storage);
                view->Describe(std::addressof(g_mod_summary));
                g_mod_summary.result = res.GetValue();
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

        /* The ExeFS side. kaiHEN's code reaches FS's objects through these methods. */
        constexpr u32 InvalidObjectResult = 0xD401;

        u32 OpenFileMethod(void *filesystem, LayeredFs::CodeFsFileOutput *out, const char *path, u32 mode) {
            const auto open = [&]() -> Result {
                fs::Path fs_path;
                R_TRY(MakePath(std::addressof(fs_path), path));
                std::unique_ptr<fs::fsa::IFile> file;
                R_TRY(static_cast<fs::fsa::IFileSystem *>(filesystem)->OpenFile(std::addressof(file), fs_path, static_cast<fs::OpenMode>(mode)));
                *out->value = file.release();
                R_SUCCEED();
            };
            return open().GetValue();
        }

        u32 ReadFileMethod(void *file, u64 *out_count, s64 offset, const LayeredFs::CodeFsFileBuffer *buffer, s64 size, u32) {
            if (size < 0 || static_cast<u64>(size) > buffer->capacity) {
                return InvalidObjectResult;
            }
            size_t read = 0;
            const Result res = static_cast<fs::fsa::IFile *>(file)->Read(std::addressof(read), offset, buffer->data, size, fs::ReadOption::None);
            *out_count = read;
            return res.GetValue();
        }

        u32 GetFileSizeMethod(void *file, s64 *out) { return static_cast<fs::fsa::IFile *>(file)->GetSize(out).GetValue(); }
        void ReleaseFileMethod(void *file) { delete static_cast<fs::fsa::IFile *>(file); }

        u32 OpenDirectoryMethod(void *filesystem, LayeredFs::CodeFsDirectoryOutput *out, const char *path, u32 mode) {
            const auto open = [&]() -> Result {
                fs::Path fs_path;
                R_TRY(MakePath(std::addressof(fs_path), path));
                std::unique_ptr<fs::fsa::IDirectory> directory;
                R_TRY(static_cast<fs::fsa::IFileSystem *>(filesystem)->OpenDirectory(std::addressof(directory), fs_path, static_cast<fs::OpenDirectoryMode>(mode)));
                *out->value = directory.release();
                R_SUCCEED();
            };
            return open().GetValue();
        }

        u32 ReadDirectoryMethod(void *directory, u64 *out_count, const LayeredFs::CodeFsDirectoryBuffer *buffer) {
            static_assert(sizeof(fs::DirectoryEntry) == sizeof(LayeredFs::CodeFsDirectoryEntry));
            static_assert(offsetof(fs::DirectoryEntry, type) == offsetof(LayeredFs::CodeFsDirectoryEntry, type));
            static_assert(offsetof(fs::DirectoryEntry, file_size) == offsetof(LayeredFs::CodeFsDirectoryEntry, file_size));
            s64 count = 0;
            const Result res = static_cast<fs::fsa::IDirectory *>(directory)->Read(std::addressof(count), static_cast<fs::DirectoryEntry *>(buffer->data), buffer->capacity / sizeof(fs::DirectoryEntry));
            *out_count = count;
            return res.GetValue();
        }

        void ReleaseDirectoryMethod(void *directory) { delete static_cast<fs::fsa::IDirectory *>(directory); }

        constexpr LayeredFs::CodeFsFileMethods FileMethods = { OpenFileMethod, ReadFileMethod, GetFileSizeMethod, ReleaseFileMethod };
        constexpr LayeredFs::CodeFsDirectoryMethods DirectoryMethods = { OpenDirectoryMethod, ReadDirectoryMethod, ReleaseDirectoryMethod };

        class ReadOnlyFileBase : public fs::fsa::IFile, public fs::impl::Newable {
            public:
                virtual ams::sf::cmif::DomainObjectId GetDomainObjectId() const override { return ams::sf::cmif::InvalidDomainObjectId; }
            private:
                virtual Result DoFlush() override { R_SUCCEED(); }
                virtual Result DoWrite(s64, const void *, size_t, const fs::WriteOption &) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result DoSetSize(s64) override { R_THROW(fs::ResultUnsupportedOperation()); }
                virtual Result DoOperateRange(void *, size_t, fs::OperationId, s64, s64, const void *, size_t) override { R_THROW(fs::ResultUnsupportedOperation()); }
        };

        /* A member of a package: a part of the package's file. */
        class PackageMemberFile final : public ReadOnlyFileBase {
            private:
                std::unique_ptr<fs::fsa::IFile> m_file;
                s64 m_offset;
                s64 m_size;
            public:
                PackageMemberFile(std::unique_ptr<fs::fsa::IFile> file, s64 offset, s64 size) : m_file(std::move(file)), m_offset(offset), m_size(size) { /* ... */ }
            private:
                virtual Result DoGetSize(s64 *out) override {
                    *out = m_size;
                    R_SUCCEED();
                }

                virtual Result DoRead(size_t *out, s64 offset, void *buffer, size_t size, const fs::ReadOption &option) override {
                    R_UNLESS(0 <= offset && offset <= m_size, fs::ResultOutOfRange());
                    R_RETURN(m_file->Read(out, m_offset + offset, buffer, std::min<s64>(size, m_size - offset), option));
                }
        };

        /* An NSO with IPS patches applied, as codefs_ips_runtime.cpp serves it. */
        class PatchedNsoFile final : public ReadOnlyFileBase {
            private:
                static constexpr u64 PatchBytesLimit     = 0x1000000;
                static constexpr size_t PatchRecordLimit = 8192;

                struct Allocation {
                    Allocation *next;
                    alignas(16) u8 data[];
                };
            private:
                std::unique_ptr<fs::fsa::IFile> m_file;
                Allocation *m_allocations;
                LayeredFs::NsoVirtualView m_view;
                LayeredFs::NsoIpsList m_patches;
                LayeredFs::NsoLz4Decoder *m_decoder;
                os::SdkMutex m_mutex;
            private:
                static void *Allocate(void *context, size_t size) {
                    auto *self = static_cast<PatchedNsoFile *>(context);
                    auto *allocation = static_cast<Allocation *>(LayeredFs::allocateZeroed(1, sizeof(Allocation) + size));
                    if (allocation == nullptr) {
                        return nullptr;
                    }
                    allocation->next   = self->m_allocations;
                    self->m_allocations = allocation;
                    return allocation->data;
                }

                static bool ReadExact(fs::fsa::IFile &file, s64 offset, void *buffer, size_t size) {
                    size_t read = 0;
                    return R_SUCCEEDED(file.Read(std::addressof(read), offset, buffer, size, fs::ReadOption::None)) && read == size;
                }

                static bool ReadSource(void *context, u64 offset, void *buffer, size_t size) {
                    return ReadExact(*static_cast<PatchedNsoFile *>(context)->m_file, offset, buffer, size);
                }

                bool LoadPatch(fs::fsa::IFileSystem &sd, const LayeredFs::CodeFsPatchFile &patch, u64 *total) {
                    if (patch.size < 8 || patch.size > PatchBytesLimit || patch.size > PatchBytesLimit - *total) {
                        return false;
                    }
                    std::unique_ptr<fs::fsa::IFile> file;
                    s64 size = 0;
                    if (R_FAILED(OpenSdFile(std::addressof(file), sd, patch.path)) || R_FAILED(file->GetSize(std::addressof(size))) || static_cast<u64>(size) != patch.size) {
                        return false;
                    }
                    auto *bytes = static_cast<u8 *>(Allocate(this, size));
                    if (bytes == nullptr || !ReadExact(*file, 0, bytes, size) || LayeredFs::appendNsoIpsRecords(std::addressof(m_patches), bytes, size, Allocate, this, PatchRecordLimit) != LayeredFs::NsoIpsStatus::Success) {
                        return false;
                    }
                    *total += patch.size;
                    return true;
                }

                bool Initialize(fs::fsa::IFileSystem &sd, const LayeredFs::CodeFsMountWorkspace &workspace, const u8 *header, u64 file_size) {
                    u64 total = 0;
                    for (size_t i = 0; i < workspace.patch_count; ++i) {
                        if (LayeredFs::nsoIpsNameMatchesBuildId(workspace.patches[i].path, header + 0x40) && !this->LoadPatch(sd, workspace.patches[i], std::addressof(total))) {
                            return false;
                        }
                    }
                    if (m_patches.count == 0) {
                        return false;
                    }
                    const LayeredFs::NsoSource source = { this, ReadSource, file_size };
                    if (LayeredFs::buildNsoVirtualView(std::addressof(m_view), source, m_patches.first) != LayeredFs::NsoViewStatus::Success) {
                        return false;
                    }
                    if (m_view.original_flags & 7) {
                        m_decoder = static_cast<LayeredFs::NsoLz4Decoder *>(Allocate(this, sizeof(*m_decoder)));
                        return m_decoder != nullptr;
                    }
                    return true;
                }
            public:
                PatchedNsoFile() : m_file(), m_allocations(nullptr), m_view(), m_patches(), m_decoder(nullptr), m_mutex() { /* ... */ }

                virtual ~PatchedNsoFile() override {
                    while (m_allocations != nullptr) {
                        auto *next = m_allocations->next;
                        LayeredFs::release(m_allocations);
                        m_allocations = next;
                    }
                }

                /* Leaves the file as it is when no patch is for it, or one cannot be used. */
                static void Apply(std::unique_ptr<fs::fsa::IFile> *file, fs::fsa::IFileSystem &sd, const LayeredFs::CodeFsMountWorkspace &workspace) {
                    s64 size = 0;
                    u8 header[LayeredFs::NsoHeaderSize];
                    if (R_FAILED((*file)->GetSize(std::addressof(size))) || size < static_cast<s64>(sizeof(header)) || !ReadExact(**file, 0, header, sizeof(header)) || std::memcmp(header, "NSO0", 4) != 0) {
                        return;
                    }
                    bool matched = false;
                    for (size_t i = 0; i < workspace.patch_count && !matched; ++i) {
                        matched = LayeredFs::nsoIpsNameMatchesBuildId(workspace.patches[i].path, header + 0x40);
                    }
                    if (!matched) {
                        return;
                    }

                    std::unique_ptr<PatchedNsoFile> patched(new PatchedNsoFile());
                    if (patched == nullptr) {
                        return;
                    }
                    patched->m_file = std::move(*file);
                    if (patched->Initialize(sd, workspace, header, size)) {
                        Log("[fs] LayeredFS: %zu IPS records applied\n", patched->m_patches.count);
                        *file = std::move(patched);
                    } else {
                        Log("[fs] LayeredFS: the IPS patches for a module cannot be used\n");
                        *file = std::move(patched->m_file);
                    }
                }
            private:
                virtual Result DoGetSize(s64 *out) override {
                    *out = m_view.virtual_size;
                    R_SUCCEED();
                }

                virtual Result DoRead(size_t *out, s64 offset, void *buffer, size_t size, const fs::ReadOption &) override {
                    std::scoped_lock lk(m_mutex);
                    LayeredFs::NsoVirtualReader reader = { m_decoder };
                    R_UNLESS(LayeredFs::readNsoVirtualView(m_view, std::addressof(reader), offset, buffer, size, out) == LayeredFs::NsoViewStatus::Success, fs::ResultDataCorrupted());
                    R_SUCCEED();
                }
        };

        /* A game's code with its mods, or with the homebrew loader as its rtld. */
        class LayeredCodeFileSystem : public fs::fsa::IFileSystem, public fs::impl::Newable {
            private:
                FileSystemPointer m_native;
                FileSystemPointer m_sd;
                LayeredFs::CodeFsMountWorkspace m_workspace;
            public:
                LayeredCodeFileSystem(FileSystemPointer native, FileSystemPointer sd) : m_native(std::move(native)), m_sd(std::move(sd)), m_workspace() { /* ... */ }

                /* False when the game's own code runs. */
                bool Initialize(ncm::ProgramId program_id, bool homebrew) {
                    const auto prepared = homebrew ? LayeredFs::prepareCodeFsHomebrewMount(m_native.get(), m_sd.get(), program_id.value, FileMethods, DirectoryMethods, std::addressof(m_workspace))
                                                   : LayeredFs::prepareCodeFsMount(m_native.get(), m_sd.get(), program_id.value, FileMethods, DirectoryMethods, std::addressof(m_workspace), AttachesModule(program_id));
                    if (prepared.status != LayeredFs::CodeFsMountStatus::Ready || m_workspace.program_id != program_id.value) {
                        if (m_workspace.loose_count > 0 || m_workspace.has_package) {
                            Log("[fs] LayeredFS: %016lx: its code mods cannot be used (identity %d, scan %d, view %d)\n", program_id.value, static_cast<int>(prepared.identity_status), static_cast<int>(prepared.scan.status), static_cast<int>(prepared.view_result));
                        }
                        return false;
                    }
                    for (size_t i = 0; i < m_workspace.view_count; ++i) {
                        const auto &entry = m_workspace.view[i];
                        if (entry.source != LayeredFs::CodeFsSource::Native) {
                            Log("[fs] LayeredFS: %s from the %s\n", entry.name, entry.source == LayeredFs::CodeFsSource::Package ? "mod's exefs.nsp" : entry.source == LayeredFs::CodeFsSource::Module ? "attach module" : homebrew ? "homebrew loader" : "mod's exefs");
                        }
                    }
                    return true;
                }
            private:
                const LayeredFs::CodeFsViewEntry *Find(const fs::Path &path) const {
                    return LayeredFs::findCodeFsViewEntry(m_workspace.view, m_workspace.view_count, path.GetString());
                }

                virtual Result DoOpenFile(std::unique_ptr<fs::fsa::IFile> *out_file, const fs::Path &path, fs::OpenMode mode) override {
                    R_UNLESS(mode == fs::OpenMode_Read, fs::ResultInvalidOpenMode());
                    const auto *entry = this->Find(path);
                    R_UNLESS(entry != nullptr, fs::ResultPathNotFound());

                    if (entry->source == LayeredFs::CodeFsSource::Package) {
                        const auto &member = m_workspace.package_files[entry->source_index];
                        std::unique_ptr<fs::fsa::IFile> file;
                        R_TRY(OpenSdFile(std::addressof(file), *m_sd, m_workspace.package_path));
                        *out_file = std::unique_ptr<fs::fsa::IFile>(new PackageMemberFile(std::move(file), member.offset, member.size));
                        R_UNLESS(*out_file != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                        R_SUCCEED();
                    }

                    /* When the SD card's file cannot be opened, the game's own is used. */
                    if (entry->source == LayeredFs::CodeFsSource::Module) {
                        R_SUCCEED_IF(R_SUCCEEDED(OpenSdFile(out_file, *m_sd, m_workspace.module_path)));
                    } else if (entry->source == LayeredFs::CodeFsSource::Loose) {
                        if (m_workspace.rtld_path[0] != 0) {
                            R_SUCCEED_IF(R_SUCCEEDED(OpenSdFile(out_file, *m_sd, m_workspace.rtld_path)));
                        } else {
                            char name[LayeredFs::CodeFsNameCapacity + 1];
                            util::TSNPrintf(name, sizeof(name), "/%s", m_workspace.loose_specs[entry->source_index].name);
                            R_SUCCEED_IF(R_SUCCEEDED(OpenSdFile(out_file, *m_sd, m_workspace.loose_path, name)));
                        }
                    }

                    R_TRY(m_native->OpenFile(out_file, path, mode));
                    if (m_workspace.patch_count > 0) {
                        PatchedNsoFile::Apply(out_file, *m_sd, m_workspace);
                    }
                    R_SUCCEED();
                }

                virtual Result DoGetEntryType(fs::DirectoryEntryType *out, const fs::Path &path) override {
                    if (path == "/") {
                        R_RETURN(m_native->GetEntryType(out, path));
                    }
                    R_UNLESS(this->Find(path) != nullptr, fs::ResultPathNotFound());
                    *out = fs::DirectoryEntryType_File;
                    R_SUCCEED();
                }

                /* Loader opens the files by name; it never lists or changes them. */
                virtual Result DoOpenDirectory(std::unique_ptr<fs::fsa::IDirectory> *out, const fs::Path &path, fs::OpenDirectoryMode mode) override { R_RETURN(m_native->OpenDirectory(out, path, mode)); }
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

        /* A program's own policy with a main from the SD card. */
        class ReplacedMainFileSystem : public fs::fsa::IFileSystem, public fs::impl::Newable {
            private:
                FileSystemPointer m_native;
                FileSystemPointer m_sd;
                const char *m_sd_path;
            public:
                ReplacedMainFileSystem(FileSystemPointer native, FileSystemPointer sd, const char *sd_path) : m_native(std::move(native)), m_sd(std::move(sd)), m_sd_path(sd_path) { /* ... */ }
            private:
                virtual Result DoOpenFile(std::unique_ptr<fs::fsa::IFile> *out_file, const fs::Path &path, fs::OpenMode mode) override {
                    R_UNLESS(mode == fs::OpenMode_Read, fs::ResultInvalidOpenMode());
                    if (path == "/main") {
                        R_RETURN(OpenSdFile(out_file, *m_sd, m_sd_path));
                    }
                    R_UNLESS(path == "/main.npdm", fs::ResultPathNotFound());
                    R_RETURN(m_native->OpenFile(out_file, path, mode));
                }

                virtual Result DoGetEntryType(fs::DirectoryEntryType *out, const fs::Path &path) override {
                    R_UNLESS(path == "/main" || path == "/main.npdm", fs::ResultPathNotFound());
                    R_RETURN(m_native->GetEntryType(out, path));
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

        /* Opens a package on the SD card as a program's code. */
        Result OpenCodePackage(FileSystemPointer *out, const char *path) {
            FileSystemPointer sd;
            R_TRY(OpenSdCard(std::addressof(sd)));
            std::unique_ptr<fs::fsa::IFile> file;
            R_TRY(OpenSdFile(std::addressof(file), *sd, path));
            std::shared_ptr<fs::IStorage> storage = fssystem::AllocateShared<fs::FileStorage>(std::move(file));
            R_UNLESS(storage != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
            auto package = fssystem::AllocateShared<fssystem::PartitionFileSystem>();
            R_UNLESS(package != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
            R_TRY(package->Initialize(std::move(storage)));
            *out = std::move(package);
            R_SUCCEED();
        }

        /* What HEN asked for the next launches. */
        constexpr const char GamePackagePath[] = "/kaihen/bin/game/exefs.nsp";
        constexpr u8 GameAttributes = 1;

        constinit os::SdkMutex g_launch_mutex;
        constinit u32 g_launch_flags = 0;
        constinit fssrv::sf::KaihenHomebrewLaunch g_launch = {};
        constinit ncm::ProgramId g_package_program_id = {};
        constinit u32 g_package_mounts = 0;
        constinit char g_package_path[fs::EntryNameLengthMax + 1] = {};

        enum class HomebrewMount {
            None,
            Switch1Game,
            Package,
        };

        HomebrewMount ObserveGameMount(ncm::ProgramId program_id, fs::ContentAttributes attr) {
            std::scoped_lock lk(g_launch_mutex);
            if (!(g_launch_flags & HomebrewLaunchFlag_Armed) || (g_launch.program_id != 0 && g_launch.program_id != program_id.value)) {
                return HomebrewMount::None;
            }
            g_launch.program_id = program_id.value;
            ++g_launch.mounts;
            if ((program_id.value >> 56) == 0x01) {
                return (g_launch_flags & HomebrewLaunchFlag_Switch1Game) ? HomebrewMount::Switch1Game : HomebrewMount::None;
            }
            const bool is_package = (g_launch_flags & HomebrewLaunchFlag_Package) && static_cast<u8>(attr) == GameAttributes && g_launch.mounts == 2;
            return is_package ? HomebrewMount::Package : HomebrewMount::None;
        }

    }

    void ApplyDataMods(std::shared_ptr<fs::IStorage> *storage, ncm::ProgramId program_id) {
        if (!g_layered_fs_enabled || !LayeredFs::isApplicationProgramId(program_id.value)) {
            return;
        }
        if (const Result res = ApplyDataModsImpl(storage, program_id); R_FAILED(res)) {
            Log("[fs] LayeredFS: %016lx runs without its RomFS mods (%x)\n", program_id.value, res.GetValue());
        }
    }

    void ApplyCodeMods(std::shared_ptr<fs::fsa::IFileSystem> *fs, ncm::ProgramId program_id, fs::ContentAttributes attr) {
        if (!LayeredFs::isApplicationProgramId(program_id.value)) {
            return;
        }

        const HomebrewMount homebrew = ObserveGameMount(program_id, attr);
        if (homebrew == HomebrewMount::Package) {
            const Result res = OpenCodePackage(fs, GamePackagePath);
            Log("[fs] %016lx starts the homebrew loader (%x)\n", program_id.value, res.GetValue());
            if (R_SUCCEEDED(res)) {
                return;
            }
        }
        if (!g_layered_fs_enabled) {
            return;
        }

        FileSystemPointer sd;
        if (R_FAILED(OpenSdCard(std::addressof(sd)))) {
            return;
        }
        auto layered = fssystem::AllocateShared<LayeredCodeFileSystem>(*fs, std::move(sd));
        if (layered != nullptr && layered->Initialize(program_id, homebrew == HomebrewMount::Switch1Game)) {
            *fs = std::move(layered);
        }
    }

    void ApplySystemCodeOverride(std::shared_ptr<fs::fsa::IFileSystem> *fs, ncm::ProgramId program_id) {
        {
            std::scoped_lock lk(g_launch_mutex);
            if (g_package_path[0] != 0 && g_package_program_id == program_id && ++g_package_mounts == 2) {
                const Result res = OpenCodePackage(fs, g_package_path);
                Log("[fs] %016lx: running sdmc:%s (%x)\n", program_id.value, g_package_path, res.GetValue());
                if (R_SUCCEEDED(res)) {
                    return;
                }
            }
        }

        const char *sd_path;
        switch (program_id.value) {
            case 0x0400000000000037: sd_path = "/kaihen/bin/ro/main"; break;
            case 0x040000000000003A: sd_path = "/kaihen/bin/hen/main"; break;
            default: return;
        }

        FileSystemPointer sd;
        fs::DirectoryEntryType type;
        if (R_FAILED(OpenSdCard(std::addressof(sd))) || !GetSdEntryType(std::addressof(type), *sd, sd_path) || type != fs::DirectoryEntryType_File) {
            return;
        }
        auto replaced = fssystem::AllocateShared<ReplacedMainFileSystem>(*fs, std::move(sd), sd_path);
        if (replaced != nullptr) {
            *fs = std::move(replaced);
            Log("[fs] %016lx: running sdmc:%s\n", program_id.value, sd_path);
        }
    }

    Result SetLayeredFsEnabled(bool enabled) {
        if (enabled) {
            FileSystemPointer sd;
            R_TRY(OpenSdCard(std::addressof(sd)));
            std::scoped_lock lk(g_config_mutex);
            ReadConfig(std::addressof(g_config), *sd);
        }
        g_layered_fs_enabled = enabled;
        Log("[fs] LayeredFS: %s\n", enabled ? "on" : "off");
        R_SUCCEED();
    }

    void SetHomebrewLaunch(u32 flags) {
        std::scoped_lock lk(g_launch_mutex);
        g_launch_flags = flags;
        g_launch       = {};
    }

    fssrv::sf::KaihenHomebrewLaunch GetHomebrewLaunch() {
        std::scoped_lock lk(g_launch_mutex);
        return g_launch;
    }

    Result SetCodePackage(const char *path, ncm::ProgramId program_id) {
        if (path[0] != 0) {
            FileSystemPointer package;
            R_TRY(OpenCodePackage(std::addressof(package), path));
        }
        std::scoped_lock lk(g_launch_mutex);
        util::Strlcpy(g_package_path, path, sizeof(g_package_path));
        g_package_program_id = program_id;
        g_package_mounts     = 0;
        R_SUCCEED();
    }

    void KeepMods(fssrv::sf::KaihenModSummary *out, std::shared_ptr<fs::IStorage> storage, Result result) {
        std::scoped_lock lk(g_view_mutex);
        g_kept_mods = std::move(storage);
        *out = g_mod_summary;
        if (R_FAILED(result)) {
            out->result = result.GetValue();
        }
    }

    void ReleaseMods() {
        std::shared_ptr<fs::IStorage> released;
        std::scoped_lock lk(g_view_mutex);
        std::swap(released, g_kept_mods);
        g_mod_summary = {};
    }

}
