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
#include "fs_host_file_system.hpp"
#include "fs_semihosting.hpp"

namespace ams::fs::emu {

    void Log(const char *fmt, ...) {
        char buf[0x200];
        std::va_list vl;
        va_start(vl, fmt);
        const int len = util::TVSNPrintf(buf, sizeof(buf), fmt, vl);
        va_end(vl);
        static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
    }

    namespace {

        class HostFile final : public fs::fsa::IFile, public fs::impl::Newable {
            private:
                s64 m_handle;
                s64 m_size;
                os::SdkMutex m_mutex;
            public:
                HostFile(s64 handle, s64 size) : m_handle(handle), m_size(size), m_mutex() { /* ... */ }

                virtual ~HostFile() {
                    semihosting::Close(m_handle);
                }
            private:
                virtual Result DoRead(size_t *out, s64 offset, void *buffer, size_t size, const fs::ReadOption &option) override {
                    AMS_UNUSED(option);

                    /* Clamp to the end of the file, as fs::fsa::IFile requires. */
                    size_t read_size = 0;
                    R_TRY(this->DryRead(std::addressof(read_size), offset, size, option, fs::OpenMode_Read));
                    if (read_size == 0) {
                        *out = 0;
                        R_SUCCEED();
                    }

                    std::scoped_lock lk(m_mutex);
                    R_UNLESS(semihosting::Seek(m_handle, offset), fs::ResultUnexpectedInLocalFileSystemE());
                    const s64 not_read = semihosting::Read(m_handle, buffer, read_size);
                    R_UNLESS(not_read >= 0 && static_cast<size_t>(not_read) <= read_size, fs::ResultUnexpectedInLocalFileSystemE());

                    *out = read_size - static_cast<size_t>(not_read);
                    R_SUCCEED();
                }

                virtual Result DoGetSize(s64 *out) override {
                    *out = m_size;
                    R_SUCCEED();
                }

                virtual Result DoFlush() override {
                    R_SUCCEED();
                }

                virtual Result DoWrite(s64 offset, const void *buffer, size_t size, const fs::WriteOption &option) override {
                    AMS_UNUSED(offset, buffer, size, option);
                    R_THROW(fs::ResultUnsupportedWriteForReadOnlyFileSystem());
                }

                virtual Result DoSetSize(s64 size) override {
                    AMS_UNUSED(size);
                    R_THROW(fs::ResultUnsupportedWriteForReadOnlyFileSystem());
                }

                virtual Result DoOperateRange(void *dst, size_t dst_size, fs::OperationId op_id, s64 offset, s64 size, const void *src, size_t src_size) override {
                    AMS_UNUSED(dst, dst_size, op_id, offset, size, src, src_size);
                    R_THROW(fs::ResultUnsupportedOperateRangeForFileServiceObjectAdapter());
                }
            public:
                virtual sf::cmif::DomainObjectId GetDomainObjectId() const override {
                    return sf::cmif::InvalidDomainObjectId;
                }
        };

        /*
         * Semihosting cannot list directories, so a directory is described by a ".dirlist"
         * index next to its entries (written by ounce/tools/mkdirlist.py). One entry per
         * line: "D <name>" for a directory, "F <size> <name>" for a file.
         */
        constexpr const char DirListName[] = ".dirlist";
        constexpr size_t DirListSizeMax = 0x2000;

        class HostDirectory final : public fs::fsa::IDirectory, public fs::impl::Newable {
            private:
                char m_list[DirListSizeMax];
                size_t m_list_size;
                size_t m_cursor;
                fs::OpenDirectoryMode m_mode;
            public:
                explicit HostDirectory(fs::OpenDirectoryMode mode) : m_list_size(0), m_cursor(0), m_mode(mode) { /* ... */ }

                bool Load(s64 handle, s64 size) {
                    if (size < 0 || static_cast<size_t>(size) > sizeof(m_list)) {
                        return false;
                    }
                    m_list_size = static_cast<size_t>(size);
                    return size == 0 || semihosting::Read(handle, m_list, size) == 0;
                }
            private:
                /* Parse the next wanted entry at or after *cursor. */
                bool Next(size_t *cursor, fs::DirectoryEntry *out) const {
                    while (*cursor < m_list_size) {
                        const char *line = m_list + *cursor;
                        size_t len = 0;
                        while (*cursor + len < m_list_size && line[len] != '\n') {
                            ++len;
                        }
                        *cursor += len + 1;
                        while (len > 0 && line[len - 1] == '\r') {
                            --len;
                        }
                        if (len < 3 || line[1] != ' ') {
                            continue;
                        }

                        const bool is_dir = line[0] == 'D';
                        if (!is_dir && line[0] != 'F') {
                            continue;
                        }
                        if ((m_mode & (is_dir ? fs::OpenDirectoryMode_Directory : fs::OpenDirectoryMode_File)) == 0) {
                            continue;
                        }

                        size_t pos = 2;
                        s64 size = 0;
                        if (!is_dir) {
                            while (pos < len && '0' <= line[pos] && line[pos] <= '9') {
                                size = size * 10 + (line[pos++] - '0');
                            }
                            if (pos >= len || line[pos] != ' ') {
                                continue;
                            }
                            ++pos;
                        }

                        const size_t name_len = len - pos;
                        if (name_len == 0 || name_len > fs::EntryNameLengthMax) {
                            continue;
                        }
                        if (out != nullptr) {
                            std::memset(out, 0, sizeof(*out));
                            std::memcpy(out->name, line + pos, name_len);
                            out->type = is_dir ? fs::DirectoryEntryType_Directory : fs::DirectoryEntryType_File;
                            out->file_size = size;
                        }
                        return true;
                    }
                    return false;
                }

                virtual Result DoRead(s64 *out_count, fs::DirectoryEntry *out_entries, s64 max_entries) override {
                    s64 count = 0;
                    while (count < max_entries && this->Next(std::addressof(m_cursor), out_entries + count)) {
                        ++count;
                    }
                    *out_count = count;
                    R_SUCCEED();
                }

                virtual Result DoGetEntryCount(s64 *out) override {
                    size_t cursor = 0;
                    s64 count = 0;
                    while (this->Next(std::addressof(cursor), nullptr)) {
                        ++count;
                    }
                    *out = count;
                    R_SUCCEED();
                }
            public:
                virtual sf::cmif::DomainObjectId GetDomainObjectId() const override {
                    return sf::cmif::InvalidDomainObjectId;
                }
        };

    }

    HostFileSystem::HostFileSystem(const char *root) {
        util::Strlcpy(m_root, root, sizeof(m_root));
    }

    Result OpenHostFile(std::unique_ptr<fs::fsa::IFile> *out, const char *host_path) {
        const s64 handle = semihosting::Open(host_path, semihosting::OpenMode_ReadBinary);
        R_UNLESS(handle >= 0, fs::ResultPathNotFound());

        const s64 size = semihosting::GetLength(handle);
        if (size < 0) {
            semihosting::Close(handle);
            R_THROW(fs::ResultPathNotFound());
        }

        auto file = std::make_unique<HostFile>(handle, size);
        if (file == nullptr) {
            semihosting::Close(handle);
            R_THROW(fs::ResultAllocationMemoryFailedInLocalFileSystemA());
        }

        *out = std::move(file);
        R_SUCCEED();
    }

    bool HostFileSystem::MakeHostPath(char *dst, size_t dst_size, const fs::Path &path) const {
        const char *rel = path.GetString();
        while (*rel == '/') {
            ++rel;
        }
        const int len = util::TSNPrintf(dst, dst_size, "%s/%s", m_root, rel);
        return len >= 0 && static_cast<size_t>(len) < dst_size;
    }

    Result HostFileSystem::DoOpenFile(std::unique_ptr<fs::fsa::IFile> *out_file, const fs::Path &path, fs::OpenMode mode) {
        R_UNLESS((mode & fs::OpenMode_Write) == 0, fs::ResultUnsupportedWriteForReadOnlyFileSystem());

        char host_path[fs::EntryNameLengthMax + 1];
        R_UNLESS(this->MakeHostPath(host_path, sizeof(host_path), path), fs::ResultTooLongPath());

        const s64 handle = semihosting::Open(host_path, semihosting::OpenMode_ReadBinary);
        Log("[fs] OpenFile(%s) -> %s\n", host_path, handle >= 0 ? "ok" : "not found");
        R_UNLESS(handle >= 0, fs::ResultPathNotFound());

        const s64 size = semihosting::GetLength(handle);
        if (size < 0) {
            semihosting::Close(handle);
            R_THROW(fs::ResultPathNotFound());
        }

        auto file = std::make_unique<HostFile>(handle, size);
        if (file == nullptr) {
            semihosting::Close(handle);
            R_THROW(fs::ResultAllocationMemoryFailedInLocalFileSystemA());
        }

        *out_file = std::move(file);
        R_SUCCEED();
    }

    Result HostFileSystem::DoGetEntryType(fs::DirectoryEntryType *out, const fs::Path &path) {
        /* The root always exists. */
        const char *str = path.GetString();
        if (str[0] == 0 || (str[0] == '/' && str[1] == 0)) {
            *out = fs::DirectoryEntryType_Directory;
            R_SUCCEED();
        }

        char host_path[fs::EntryNameLengthMax + 1];
        R_UNLESS(this->MakeHostPath(host_path, sizeof(host_path), path), fs::ResultTooLongPath());

        /* Semihosting can only tell us whether a file opens: a directory has a .dirlist. */
        char list_path[fs::EntryNameLengthMax + 1];
        const int list_len = util::TSNPrintf(list_path, sizeof(list_path), "%s/%s", host_path, DirListName);
        if (list_len >= 0 && static_cast<size_t>(list_len) < sizeof(list_path)) {
            const s64 list = semihosting::Open(list_path, semihosting::OpenMode_ReadBinary);
            if (list >= 0) {
                semihosting::Close(list);
                *out = fs::DirectoryEntryType_Directory;
                R_SUCCEED();
            }
        }

        const s64 handle = semihosting::Open(host_path, semihosting::OpenMode_ReadBinary);
        R_UNLESS(handle >= 0, fs::ResultPathNotFound());
        semihosting::Close(handle);

        *out = fs::DirectoryEntryType_File;
        R_SUCCEED();
    }

    Result HostFileSystem::DoOpenDirectory(std::unique_ptr<fs::fsa::IDirectory> *out_dir, const fs::Path &path, fs::OpenDirectoryMode mode) {
        char host_path[fs::EntryNameLengthMax + 1];
        R_UNLESS(this->MakeHostPath(host_path, sizeof(host_path), path), fs::ResultTooLongPath());
        char list_path[fs::EntryNameLengthMax + 1];
        const int list_len = util::TSNPrintf(list_path, sizeof(list_path), "%s/%s", host_path, DirListName);
        R_UNLESS(list_len >= 0 && static_cast<size_t>(list_len) < sizeof(list_path), fs::ResultTooLongPath());

        const s64 handle = semihosting::Open(list_path, semihosting::OpenMode_ReadBinary);
        Log("[fs] OpenDirectory(%s) -> %s\n", host_path, handle >= 0 ? "ok" : "no .dirlist");
        R_UNLESS(handle >= 0, fs::ResultPathNotFound());
        ON_SCOPE_EXIT { semihosting::Close(handle); };

        auto dir = std::make_unique<HostDirectory>(mode);
        R_UNLESS(dir != nullptr, fs::ResultAllocationMemoryFailedInLocalFileSystemA());
        R_UNLESS(dir->Load(handle, semihosting::GetLength(handle)), fs::ResultUnexpectedInLocalFileSystemE());

        *out_dir = std::move(dir);
        R_SUCCEED();
    }

    Result HostFileSystem::DoCommit() {
        R_SUCCEED();
    }

    Result HostFileSystem::DoCreateFile(const fs::Path &path, s64 size, int flags) {
        AMS_UNUSED(path, size, flags);
        R_THROW(fs::ResultUnsupportedWriteForReadOnlyFileSystem());
    }

    Result HostFileSystem::DoDeleteFile(const fs::Path &path) {
        AMS_UNUSED(path);
        R_THROW(fs::ResultUnsupportedWriteForReadOnlyFileSystem());
    }

    Result HostFileSystem::DoCreateDirectory(const fs::Path &path) {
        AMS_UNUSED(path);
        R_THROW(fs::ResultUnsupportedWriteForReadOnlyFileSystem());
    }

    Result HostFileSystem::DoDeleteDirectory(const fs::Path &path) {
        AMS_UNUSED(path);
        R_THROW(fs::ResultUnsupportedWriteForReadOnlyFileSystem());
    }

    Result HostFileSystem::DoDeleteDirectoryRecursively(const fs::Path &path) {
        AMS_UNUSED(path);
        R_THROW(fs::ResultUnsupportedWriteForReadOnlyFileSystem());
    }

    Result HostFileSystem::DoRenameFile(const fs::Path &old_path, const fs::Path &new_path) {
        AMS_UNUSED(old_path, new_path);
        R_THROW(fs::ResultUnsupportedWriteForReadOnlyFileSystem());
    }

    Result HostFileSystem::DoRenameDirectory(const fs::Path &old_path, const fs::Path &new_path) {
        AMS_UNUSED(old_path, new_path);
        R_THROW(fs::ResultUnsupportedWriteForReadOnlyFileSystem());
    }

    Result HostFileSystem::DoCleanDirectoryRecursively(const fs::Path &path) {
        AMS_UNUSED(path);
        R_THROW(fs::ResultUnsupportedWriteForReadOnlyFileSystem());
    }

}
