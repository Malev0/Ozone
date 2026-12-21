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

namespace ams::fssystem {

    namespace {

        /* A concatenation file: the parts, opened with the open mode of the file. */
        class ConcatenationFile final : public fs::fsa::IFile, public fs::impl::Newable {
            private:
                ConcatenationFileSystem *m_fs;
                fs::Path m_path;
                fs::OpenMode m_mode;
                s64 m_split_size;
                std::unique_ptr<fs::fsa::IFile> m_parts[ConcatenationFileSystem::PartCountMax];
                int m_part_count;
                s64 m_size;
                os::SdkMutex m_mutex;
                std::shared_ptr<fs::fsa::IFileSystem> m_base_fs;
            public:
                ConcatenationFile(ConcatenationFileSystem *fs, std::shared_ptr<fs::fsa::IFileSystem> base_fs, fs::OpenMode mode, s64 split_size) : m_fs(fs), m_path(), m_mode(mode), m_split_size(split_size), m_part_count(0), m_size(0), m_mutex(), m_base_fs(std::move(base_fs)) { /* ... */ }

                Result Initialize(const fs::Path &path) {
                    R_TRY(m_path.Initialize(path));

                    /* Open the parts that exist. */
                    int count;
                    R_TRY(m_fs->CountParts(std::addressof(count), path));
                    R_UNLESS(count > 0, fs::ResultPathNotFound());

                    m_size = 0;
                    for (int i = 0; i < count; ++i) {
                        fs::Path part_path;
                        R_TRY(m_fs->GetPartPath(std::addressof(part_path), path, i));
                        R_TRY(m_base_fs->OpenFile(std::addressof(m_parts[i]), part_path, m_mode));

                        s64 part_size;
                        R_TRY(m_parts[i]->GetSize(std::addressof(part_size)));

                        /* Every part but the last is full. */
                        if (i + 1 < count) {
                            R_UNLESS(part_size == m_split_size, fs::ResultInvalidOffset());
                        }
                        m_size += part_size;
                    }
                    m_part_count = count;
                    R_SUCCEED();
                }
            public:
                virtual sf::cmif::DomainObjectId GetDomainObjectId() const override {
                    return sf::cmif::InvalidDomainObjectId;
                }
            private:
                virtual Result DoRead(size_t *out, s64 offset, void *buffer, size_t size, const fs::ReadOption &option) override {
                    std::scoped_lock lk(m_mutex);

                    /* Reading outside the file reads nothing. */
                    if (offset >= m_size || size == 0) {
                        *out = 0;
                        R_SUCCEED();
                    }

                    size_t total = 0;
                    s64 cur_offset = offset;
                    size_t remaining = static_cast<size_t>(std::min<s64>(static_cast<s64>(size), m_size - offset));
                    while (remaining > 0) {
                        const int index = static_cast<int>(cur_offset / m_split_size);
                        const s64 part_offset = cur_offset % m_split_size;
                        const size_t chunk = static_cast<size_t>(std::min<s64>(static_cast<s64>(remaining), m_split_size - part_offset));

                        size_t read;
                        R_TRY(m_parts[index]->Read(std::addressof(read), part_offset, static_cast<u8 *>(buffer) + total, chunk, option));
                        total      += read;
                        cur_offset += read;
                        remaining  -= read;
                        if (read < chunk) {
                            break;
                        }
                    }

                    *out = total;
                    R_SUCCEED();
                }

                virtual Result DoGetSize(s64 *out) override {
                    std::scoped_lock lk(m_mutex);
                    *out = m_size;
                    R_SUCCEED();
                }

                virtual Result DoFlush() override {
                    std::scoped_lock lk(m_mutex);
                    R_SUCCEED_IF((m_mode & fs::OpenMode_Write) == 0);
                    for (int i = 0; i < m_part_count; ++i) {
                        R_TRY(m_parts[i]->Flush());
                    }
                    R_SUCCEED();
                }

                virtual Result DoWrite(s64 offset, const void *buffer, size_t size, const fs::WriteOption &option) override {
                    std::scoped_lock lk(m_mutex);

                    R_SUCCEED_IF(size == 0);

                    /* Growing needs the append mode, as for other files. */
                    if (offset + static_cast<s64>(size) > m_size) {
                        R_UNLESS((m_mode & fs::OpenMode_AllowAppend) != 0, fs::ResultFileExtensionWithoutOpenModeAllowAppend());
                        R_TRY(this->SetSizeImpl(offset + static_cast<s64>(size)));
                    }

                    size_t total = 0;
                    s64 cur_offset = offset;
                    size_t remaining = size;
                    bool needs_flush = false;
                    while (remaining > 0) {
                        const int index = static_cast<int>(cur_offset / m_split_size);
                        const s64 part_offset = cur_offset % m_split_size;
                        const size_t chunk = static_cast<size_t>(std::min<s64>(static_cast<s64>(remaining), m_split_size - part_offset));

                        R_TRY(m_parts[index]->Write(part_offset, static_cast<const u8 *>(buffer) + total, chunk, fs::WriteOption::None));
                        needs_flush = needs_flush || (option.HasFlushFlag());
                        total      += chunk;
                        cur_offset += chunk;
                        remaining  -= chunk;
                    }

                    if (needs_flush) {
                        for (int i = 0; i < m_part_count; ++i) {
                            R_TRY(m_parts[i]->Flush());
                        }
                    }
                    R_SUCCEED();
                }

                virtual Result DoSetSize(s64 size) override {
                    std::scoped_lock lk(m_mutex);
                    R_RETURN(this->SetSizeImpl(size));
                }

                Result SetSizeImpl(s64 size) {
                    R_UNLESS(size >= 0, fs::ResultOutOfRange());
                    R_SUCCEED_IF(size == m_size);

                    const int new_count = (size == 0) ? 1 : static_cast<int>((size + m_split_size - 1) / m_split_size);
                    R_UNLESS(new_count <= ConcatenationFileSystem::PartCountMax, fs::ResultOutOfRange());

                    if (new_count > m_part_count) {
                        /* The old last part becomes full; new parts are created and opened. */
                        R_TRY(m_parts[m_part_count - 1]->SetSize(m_split_size));
                        for (int i = m_part_count; i < new_count; ++i) {
                            fs::Path part_path;
                            R_TRY(m_fs->GetPartPath(std::addressof(part_path), m_path, i));
                            const s64 part_size = (i + 1 < new_count) ? m_split_size : (size - m_split_size * i);
                            R_TRY(m_base_fs->CreateFile(part_path, part_size));
                            R_TRY(m_base_fs->OpenFile(std::addressof(m_parts[i]), part_path, m_mode));
                            ++m_part_count;
                        }
                    } else {
                        /* Remove the parts past the new end, then resize the last part. */
                        for (int i = m_part_count - 1; i >= new_count; --i) {
                            m_parts[i].reset();
                            fs::Path part_path;
                            R_TRY(m_fs->GetPartPath(std::addressof(part_path), m_path, i));
                            R_TRY(m_base_fs->DeleteFile(part_path));
                        }
                        m_part_count = new_count;
                        R_TRY(m_parts[new_count - 1]->SetSize(size - m_split_size * (new_count - 1)));
                    }

                    m_size = size;
                    R_SUCCEED();
                }

                virtual Result DoOperateRange(void *dst, size_t dst_size, fs::OperationId op_id, s64 offset, s64 size, const void *src, size_t src_size) override {
                    AMS_UNUSED(dst, dst_size, offset, size, src, src_size);
                    R_UNLESS(op_id == fs::OperationId::Invalidate, fs::ResultUnsupportedOperateRangeForConcatenationFile());
                    R_SUCCEED();
                }
        };

        /* The directory: the base directory's entries, with concatenation files shown as files. */
        class ConcatenationDirectory final : public fs::fsa::IDirectory, public fs::impl::Newable {
            private:
                ConcatenationFileSystem *m_fs;
                std::unique_ptr<fs::fsa::IDirectory> m_base_dir;
                fs::Path m_path;
                fs::OpenDirectoryMode m_mode;
            public:
                ConcatenationDirectory(ConcatenationFileSystem *fs, fs::OpenDirectoryMode mode) : m_fs(fs), m_base_dir(), m_path(), m_mode(mode) { /* ... */ }

                Result Initialize(std::shared_ptr<fs::fsa::IFileSystem> &base_fs, const fs::Path &path) {
                    R_TRY(m_path.Initialize(path));
                    /* Read both kinds, filter here. */
                    R_RETURN(base_fs->OpenDirectory(std::addressof(m_base_dir), path, static_cast<fs::OpenDirectoryMode>(fs::OpenDirectoryMode_Directory | fs::OpenDirectoryMode_File)));
                }
            public:
                virtual sf::cmif::DomainObjectId GetDomainObjectId() const override {
                    return sf::cmif::InvalidDomainObjectId;
                }
            private:
                bool IsWanted(fs::DirectoryEntryType type) const {
                    return (type == fs::DirectoryEntryType_Directory) ? ((m_mode & fs::OpenDirectoryMode_Directory) != 0) : ((m_mode & fs::OpenDirectoryMode_File) != 0);
                }

                /* Reads one visible entry. */
                Result ReadOne(bool *out_found, fs::DirectoryEntry *out) {
                    while (true) {
                        s64 count;
                        R_TRY(m_base_dir->Read(std::addressof(count), out, 1));
                        if (count == 0) {
                            *out_found = false;
                            R_SUCCEED();
                        }

                        if (out->type == fs::DirectoryEntryType_Directory) {
                            fs::Path child;
                            R_TRY(child.Initialize(m_path));
                            R_TRY(child.AppendChild(out->name));

                            bool is_concat = false;
                            R_TRY(m_fs->IsConcatenationFile(std::addressof(is_concat), child));
                            if (is_concat) {
                                out->type = fs::DirectoryEntryType_File;
                                R_TRY(m_fs->GetContentSize(std::addressof(out->file_size), child));
                            }
                        }

                        if (this->IsWanted(static_cast<fs::DirectoryEntryType>(out->type))) {
                            *out_found = true;
                            R_SUCCEED();
                        }
                    }
                }

                virtual Result DoRead(s64 *out_count, fs::DirectoryEntry *out_entries, s64 max_entries) override {
                    s64 count = 0;
                    while (count < max_entries) {
                        bool found;
                        R_TRY(this->ReadOne(std::addressof(found), std::addressof(out_entries[count])));
                        if (!found) {
                            break;
                        }
                        ++count;
                    }
                    *out_count = count;
                    R_SUCCEED();
                }

                virtual Result DoGetEntryCount(s64 *out) override {
                    /* Count with a second iteration over the same directory. */
                    ConcatenationDirectory counter(m_fs, m_mode);
                    R_TRY(counter.m_path.Initialize(m_path));
                    R_TRY(m_fs->OpenBaseDirectory(std::addressof(counter.m_base_dir), m_path));

                    s64 total = 0;
                    while (true) {
                        bool found;
                        fs::DirectoryEntry entry;
                        R_TRY(counter.ReadOne(std::addressof(found), std::addressof(entry)));
                        if (!found) {
                            break;
                        }
                        ++total;
                    }
                    *out = total;
                    R_SUCCEED();
                }
        };

    }

    Result ConcatenationFileSystem::IsConcatenationFile(bool *out, const fs::Path &path) {
        /* The root and anything that is not a directory is not a concatenation file. */
        fs::DirectoryEntryType type;
        R_TRY(m_base_fs->GetEntryType(std::addressof(type), path));
        if (type != fs::DirectoryEntryType_Directory) {
            *out = false;
            R_SUCCEED();
        }

        char attr = 0;
        const Result res = m_base_fs->QueryEntry(std::addressof(attr), sizeof(attr), nullptr, 0, fs::fsa::QueryId::IsConcatenationFile, path);
        *out = R_SUCCEEDED(res) && attr != 0;
        R_SUCCEED();
    }

    Result ConcatenationFileSystem::GetPartPath(fs::Path *out, const fs::Path &path, int index) {
        R_TRY(out->InitializeWithFormat("%s/%02d", path.GetString(), index));
        R_RETURN(out->Normalize(fs::PathFlags{}));
    }

    Result ConcatenationFileSystem::CountParts(int *out, const fs::Path &path) {
        int count = 0;
        while (count < PartCountMax) {
            fs::Path part_path;
            R_TRY(this->GetPartPath(std::addressof(part_path), path, count));

            fs::DirectoryEntryType type;
            const Result res = m_base_fs->GetEntryType(std::addressof(type), part_path);
            if (R_FAILED(res) || type != fs::DirectoryEntryType_File) {
                break;
            }
            ++count;
        }
        *out = count;
        R_SUCCEED();
    }

    Result ConcatenationFileSystem::GetContentSize(s64 *out, const fs::Path &path) {
        int count;
        R_TRY(this->CountParts(std::addressof(count), path));

        s64 size = 0;
        for (int i = 0; i < count; ++i) {
            fs::Path part_path;
            R_TRY(this->GetPartPath(std::addressof(part_path), path, i));

            std::unique_ptr<fs::fsa::IFile> file;
            R_TRY(m_base_fs->OpenFile(std::addressof(file), part_path, fs::OpenMode_Read));

            s64 part_size;
            R_TRY(file->GetSize(std::addressof(part_size)));
            size += part_size;
        }
        *out = size;
        R_SUCCEED();
    }

    Result ConcatenationFileSystem::OpenBaseDirectory(std::unique_ptr<fs::fsa::IDirectory> *out, const fs::Path &path) {
        R_RETURN(m_base_fs->OpenDirectory(out, path, static_cast<fs::OpenDirectoryMode>(fs::OpenDirectoryMode_Directory | fs::OpenDirectoryMode_File)));
    }

    Result ConcatenationFileSystem::DoCreateFile(const fs::Path &path, s64 size, int option) {
        /* Small files are plain files. */
        if (size <= m_split_size && (option & fs::CreateOption_BigFile) == 0) {
            R_RETURN(m_base_fs->CreateFile(path, size, option));
        }

        /* A concatenation file is a directory with the archive attribute and the parts in it. */
        const s64 part_count = (size == 0) ? 1 : (size + m_split_size - 1) / m_split_size;
        R_UNLESS(part_count <= PartCountMax, fs::ResultOutOfRange());

        R_TRY(m_base_fs->CreateDirectory(path));

        auto cleanup_guard = SCOPE_GUARD { R_DISCARD(m_base_fs->DeleteDirectoryRecursively(path)); };
        R_TRY(m_base_fs->QueryEntry(nullptr, 0, nullptr, 0, fs::fsa::QueryId::SetConcatenationFileAttribute, path));

        for (s64 i = 0; i < part_count; ++i) {
            fs::Path part_path;
            R_TRY(this->GetPartPath(std::addressof(part_path), path, static_cast<int>(i)));
            const s64 part_size = (i + 1 < part_count) ? m_split_size : (size - m_split_size * i);
            R_TRY(m_base_fs->CreateFile(part_path, part_size, fs::CreateOption_None));
        }

        cleanup_guard.Cancel();
        R_SUCCEED();
    }

    Result ConcatenationFileSystem::DoDeleteFile(const fs::Path &path) {
        bool is_concat;
        R_TRY(this->IsConcatenationFile(std::addressof(is_concat), path));
        if (is_concat) {
            R_RETURN(m_base_fs->DeleteDirectoryRecursively(path));
        }
        R_RETURN(m_base_fs->DeleteFile(path));
    }

    Result ConcatenationFileSystem::DoCreateDirectory(const fs::Path &path) {
        R_RETURN(m_base_fs->CreateDirectory(path));
    }

    Result ConcatenationFileSystem::DoDeleteDirectory(const fs::Path &path) {
        bool is_concat;
        R_TRY(this->IsConcatenationFile(std::addressof(is_concat), path));
        R_UNLESS(!is_concat, fs::ResultPathNotFound());
        R_RETURN(m_base_fs->DeleteDirectory(path));
    }

    Result ConcatenationFileSystem::DoDeleteDirectoryRecursively(const fs::Path &path) {
        bool is_concat;
        R_TRY(this->IsConcatenationFile(std::addressof(is_concat), path));
        R_UNLESS(!is_concat, fs::ResultPathNotFound());
        R_RETURN(m_base_fs->DeleteDirectoryRecursively(path));
    }

    Result ConcatenationFileSystem::DoRenameFile(const fs::Path &old_path, const fs::Path &new_path) {
        /* A concatenation file is renamed as the directory it is. */
        bool is_concat;
        R_TRY(this->IsConcatenationFile(std::addressof(is_concat), old_path));
        if (is_concat) {
            R_RETURN(m_base_fs->RenameDirectory(old_path, new_path));
        }
        R_RETURN(m_base_fs->RenameFile(old_path, new_path));
    }

    Result ConcatenationFileSystem::DoRenameDirectory(const fs::Path &old_path, const fs::Path &new_path) {
        bool is_concat;
        R_TRY(this->IsConcatenationFile(std::addressof(is_concat), old_path));
        R_UNLESS(!is_concat, fs::ResultPathNotFound());
        R_RETURN(m_base_fs->RenameDirectory(old_path, new_path));
    }

    Result ConcatenationFileSystem::DoGetEntryType(fs::DirectoryEntryType *out, const fs::Path &path) {
        R_TRY(m_base_fs->GetEntryType(out, path));
        if (*out == fs::DirectoryEntryType_Directory) {
            bool is_concat;
            R_TRY(this->IsConcatenationFile(std::addressof(is_concat), path));
            if (is_concat) {
                *out = fs::DirectoryEntryType_File;
            }
        }
        R_SUCCEED();
    }

    Result ConcatenationFileSystem::DoOpenFile(std::unique_ptr<fs::fsa::IFile> *out_file, const fs::Path &path, fs::OpenMode mode) {
        bool is_concat;
        R_TRY(this->IsConcatenationFile(std::addressof(is_concat), path));
        if (!is_concat) {
            R_RETURN(m_base_fs->OpenFile(out_file, path, mode));
        }

        auto file = std::make_unique<ConcatenationFile>(this, m_base_fs, mode, m_split_size);
        R_UNLESS(file != nullptr, fs::ResultAllocationMemoryFailedInConcatenationFileSystemA());
        R_TRY(file->Initialize(path));

        *out_file = std::move(file);
        R_SUCCEED();
    }

    Result ConcatenationFileSystem::DoOpenDirectory(std::unique_ptr<fs::fsa::IDirectory> *out_dir, const fs::Path &path, fs::OpenDirectoryMode mode) {
        /* A concatenation file is not a directory. */
        bool is_concat;
        R_TRY(this->IsConcatenationFile(std::addressof(is_concat), path));
        R_UNLESS(!is_concat, fs::ResultPathNotFound());

        auto dir = std::make_unique<ConcatenationDirectory>(this, mode);
        R_UNLESS(dir != nullptr, fs::ResultAllocationMemoryFailedInConcatenationFileSystemB());
        R_TRY(dir->Initialize(m_base_fs, path));

        *out_dir = std::move(dir);
        R_SUCCEED();
    }

    Result ConcatenationFileSystem::DoCommit() {
        R_RETURN(m_base_fs->Commit());
    }

    Result ConcatenationFileSystem::DoGetFreeSpaceSize(s64 *out, const fs::Path &path) {
        R_RETURN(m_base_fs->GetFreeSpaceSize(out, path));
    }

    Result ConcatenationFileSystem::DoGetTotalSpaceSize(s64 *out, const fs::Path &path) {
        R_RETURN(m_base_fs->GetTotalSpaceSize(out, path));
    }

    Result ConcatenationFileSystem::DoCleanDirectoryRecursively(const fs::Path &path) {
        R_RETURN(m_base_fs->CleanDirectoryRecursively(path));
    }

    Result ConcatenationFileSystem::DoGetFileTimeStampRaw(fs::FileTimeStampRaw *out, const fs::Path &path) {
        R_RETURN(m_base_fs->GetFileTimeStampRaw(out, path));
    }

    Result ConcatenationFileSystem::DoQueryEntry(char *dst, size_t dst_size, const char *src, size_t src_size, fs::fsa::QueryId query, const fs::Path &path) {
        R_RETURN(m_base_fs->QueryEntry(dst, dst_size, src, src_size, query, path));
    }

}
