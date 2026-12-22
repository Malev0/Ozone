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
                fs::OpenMode m_mode;
                bool m_live;
                os::SdkMutex m_mutex;
            public:
                /* A live file's size is asked for each time, as the host may change it. */
                HostFile(s64 handle, s64 size, fs::OpenMode mode, bool live) : m_handle(handle), m_size(size), m_mode(mode), m_live(live), m_mutex() { /* ... */ }

                virtual ~HostFile() {
                    semihosting::Close(m_handle);
                }
            private:
                virtual Result DoRead(size_t *out, s64 offset, void *buffer, size_t size, const fs::ReadOption &option) override {
                    AMS_UNUSED(option);

                    /* Clamp to the end of the file, as fs::fsa::IFile requires. */
                    size_t read_size = 0;
                    R_TRY(this->DryRead(std::addressof(read_size), offset, size, option, m_mode));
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
                    if (m_live) {
                        const s64 size = semihosting::GetLength(m_handle);
                        R_UNLESS(size >= 0, fs::ResultUnexpectedInLocalFileSystemE());
                        *out = size;
                    } else {
                        *out = m_size;
                    }
                    R_SUCCEED();
                }

                virtual Result DoFlush() override {
                    R_SUCCEED();
                }

                virtual Result DoWrite(s64 offset, const void *buffer, size_t size, const fs::WriteOption &option) override {
                    bool need_append = false;
                    R_TRY(this->DryWrite(std::addressof(need_append), offset, size, option, m_mode));

                    std::scoped_lock lk(m_mutex);
                    R_UNLESS(semihosting::Seek(m_handle, offset), fs::ResultUnexpectedInLocalFileSystemE());
                    R_UNLESS(semihosting::Write(m_handle, buffer, size) == 0, fs::ResultNotEnoughFreeSpace());
                    R_SUCCEED();
                }

                virtual Result DoSetSize(s64 size) override {
                    R_TRY(this->DrySetSize(size, m_mode));

                    std::scoped_lock lk(m_mutex);
                    R_UNLESS(semihosting::SetLength(m_handle, size), fs::ResultNotEnoughFreeSpace());
                    R_SUCCEED();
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
         * index in it, which QEMU makes up from the folder when it is opened. One entry per
         * line: "D <name>" for a directory, "F <size> <name>" for a file.
         */
        constexpr const char DirListName[] = ".dirlist";
        constexpr s64 DirListSizeMax = 4_MB;

        /*
         * Names a FAT card cannot have. This also keeps a path inside its root: Windows
         * takes a backslash for a separator and a colon for a drive or a stream.
         */
        bool IsValidRelativePath(const char *path) {
            const char *component = path;
            for (const char *cur = path; ; ++cur) {
                if (*cur == '/' || *cur == 0) {
                    if (cur - component == 2 && component[0] == '.' && component[1] == '.') {
                        return false;
                    }
                    if (*cur == 0) {
                        return true;
                    }
                    component = cur + 1;
                } else if (static_cast<u8>(*cur) < 0x20 || std::strchr("\\:*?\"<>|", *cur) != nullptr) {
                    return false;
                }
            }
        }

        class HostDirectory final : public fs::fsa::IDirectory, public fs::impl::Newable {
            private:
                std::unique_ptr<char[]> m_list;
                size_t m_list_size;
                size_t m_cursor;
                fs::OpenDirectoryMode m_mode;
            public:
                explicit HostDirectory(fs::OpenDirectoryMode mode) : m_list(), m_list_size(0), m_cursor(0), m_mode(mode) { /* ... */ }

                bool Load(s64 handle, s64 size) {
                    if (size < 0 || size > DirListSizeMax) {
                        return false;
                    }
                    if (size == 0) {
                        return true;
                    }
                    m_list = std::unique_ptr<char[]>(new (std::nothrow) char[size]);
                    if (m_list == nullptr || semihosting::Read(handle, m_list.get(), size) != 0) {
                        return false;
                    }
                    m_list_size = static_cast<size_t>(size);
                    return true;
                }
            private:
                /* Parse the next wanted entry at or after *cursor. */
                bool Next(size_t *cursor, fs::DirectoryEntry *out) const {
                    while (*cursor < m_list_size) {
                        const char *line = m_list.get() + *cursor;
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

    HostFileSystem::HostFileSystem(const char *root, bool writable) : m_writable(writable) {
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

        auto file = std::make_unique<HostFile>(handle, size, fs::OpenMode_Read, false);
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
        if (!IsValidRelativePath(rel)) {
            return false;
        }
        const int len = util::TSNPrintf(dst, dst_size, "%s/%s", m_root, rel);
        return len >= 0 && static_cast<size_t>(len) < dst_size;
    }

    Result HostFileSystem::DoOpenFile(std::unique_ptr<fs::fsa::IFile> *out_file, const fs::Path &path, fs::OpenMode mode) {
        const bool write = (mode & fs::OpenMode_Write) != 0;
        R_UNLESS(!write || m_writable, fs::ResultUnsupportedWriteForReadOnlyFileSystem());

        char host_path[fs::EntryNameLengthMax + 1];
        R_UNLESS(this->MakeHostPath(host_path, sizeof(host_path), path), fs::ResultTooLongPath());

        const s64 handle = semihosting::Open(host_path, write ? semihosting::OpenMode_ReadWriteBinary : semihosting::OpenMode_ReadBinary);
        Log("[fs] OpenFile(%s) -> %s\n", host_path, handle >= 0 ? "ok" : "not found");
        R_UNLESS(handle >= 0, fs::ResultPathNotFound());

        const s64 size = semihosting::GetLength(handle);
        if (size < 0) {
            semihosting::Close(handle);
            R_THROW(fs::ResultPathNotFound());
        }

        auto file = std::make_unique<HostFile>(handle, size, mode, m_writable);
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

    Result HostFileSystem::DoGetFileTimeStampRaw(fs::FileTimeStampRaw *out, const fs::Path &path) {
        char host_path[fs::EntryNameLengthMax + 1];
        R_UNLESS(this->MakeHostPath(host_path, sizeof(host_path), path), fs::ResultTooLongPath());

        /* QEMU answers "<file>/.filetimes" with the three times in decimal. */
        char times_path[fs::EntryNameLengthMax + 1];
        const int path_len = util::TSNPrintf(times_path, sizeof(times_path), "%s/.filetimes", host_path);
        R_UNLESS(path_len >= 0 && static_cast<size_t>(path_len) < sizeof(times_path), fs::ResultTooLongPath());

        const s64 handle = semihosting::Open(times_path, semihosting::OpenMode_ReadBinary);
        R_UNLESS(handle >= 0, fs::ResultPathNotFound());
        ON_SCOPE_EXIT { semihosting::Close(handle); };

        char text[0x60] = {};
        const s64 size = semihosting::GetLength(handle);
        R_UNLESS(0 < size && size < static_cast<s64>(sizeof(text)), fs::ResultUnexpectedInLocalFileSystemE());
        R_UNLESS(semihosting::Read(handle, text, size) == 0, fs::ResultUnexpectedInLocalFileSystemE());

        s64 times[3] = {};
        const char *cur = text;
        for (auto &time : times) {
            while (*cur == ' ') {
                ++cur;
            }
            while ('0' <= *cur && *cur <= '9') {
                time = time * 10 + (*(cur++) - '0');
            }
        }

        /* Homebrew knows the last member as "is valid". */
        *out = {};
        out->create        = times[0];
        out->modify        = times[1];
        out->access        = times[2];
        out->is_local_time = true;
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

    Result HostFileSystem::MakeWritablePath(char *dst, size_t dst_size, const fs::Path &path) const {
        R_UNLESS(m_writable, fs::ResultUnsupportedWriteForReadOnlyFileSystem());
        R_UNLESS(this->MakeHostPath(dst, dst_size, path), fs::ResultInvalidPath());
        R_SUCCEED();
    }

    Result HostFileSystem::EnsureNotFound(const fs::Path &path) {
        fs::DirectoryEntryType type;
        R_UNLESS(R_FAILED(this->DoGetEntryType(std::addressof(type), path)), fs::ResultPathAlreadyExists());
        R_SUCCEED();
    }

    Result HostFileSystem::EnsureType(const fs::Path &path, fs::DirectoryEntryType wanted) {
        fs::DirectoryEntryType type;
        R_TRY(this->DoGetEntryType(std::addressof(type), path));
        R_UNLESS(type == wanted, fs::ResultPathNotFound());
        R_SUCCEED();
    }

    Result HostFileSystem::DoCreateFile(const fs::Path &path, s64 size, int flags) {
        /* Big files are split only on a real FAT32 card. */
        AMS_UNUSED(flags);

        char host_path[fs::EntryNameLengthMax + 1];
        R_TRY(this->MakeWritablePath(host_path, sizeof(host_path), path));
        R_TRY(this->EnsureNotFound(path));

        const s64 handle = semihosting::Open(host_path, semihosting::OpenMode_CreateBinary);
        R_UNLESS(handle >= 0, fs::ResultPathNotFound());
        const bool sized = size == 0 || semihosting::SetLength(handle, size);
        semihosting::Close(handle);
        if (!sized) {
            semihosting::Remove(host_path);
            R_THROW(fs::ResultNotEnoughFreeSpace());
        }
        R_SUCCEED();
    }

    Result HostFileSystem::DoDeleteFile(const fs::Path &path) {
        char host_path[fs::EntryNameLengthMax + 1];
        R_TRY(this->MakeWritablePath(host_path, sizeof(host_path), path));
        R_TRY(this->EnsureType(path, fs::DirectoryEntryType_File));
        R_UNLESS(semihosting::Remove(host_path), fs::ResultTargetLocked());
        R_SUCCEED();
    }

    Result HostFileSystem::DoCreateDirectory(const fs::Path &path) {
        char host_path[fs::EntryNameLengthMax + 1];
        R_TRY(this->MakeWritablePath(host_path, sizeof(host_path), path));
        R_TRY(this->EnsureNotFound(path));
        R_UNLESS(semihosting::MakeDirectory(host_path), fs::ResultPathNotFound());
        R_SUCCEED();
    }

    Result HostFileSystem::DoDeleteDirectory(const fs::Path &path) {
        char host_path[fs::EntryNameLengthMax + 1];
        R_TRY(this->MakeWritablePath(host_path, sizeof(host_path), path));
        R_TRY(this->EnsureType(path, fs::DirectoryEntryType_Directory));

        s64 count;
        {
            std::unique_ptr<fs::fsa::IDirectory> dir;
            R_TRY(this->DoOpenDirectory(std::addressof(dir), path, fs::OpenDirectoryMode_All));
            R_TRY(dir->GetEntryCount(std::addressof(count)));
        }
        R_UNLESS(count == 0, fs::ResultDirectoryNotEmpty());
        R_UNLESS(semihosting::Remove(host_path), fs::ResultTargetLocked());
        R_SUCCEED();
    }

    Result HostFileSystem::DeleteRecursively(const fs::Path &path, bool keep_root) {
        R_UNLESS(m_writable, fs::ResultUnsupportedWriteForReadOnlyFileSystem());
        R_TRY(this->EnsureType(path, fs::DirectoryEntryType_Directory));

        /* The list is taken when the directory is opened, so entries can go while it is read. */
        std::unique_ptr<fs::fsa::IDirectory> dir;
        R_TRY(this->DoOpenDirectory(std::addressof(dir), path, fs::OpenDirectoryMode_All));

        auto entry = std::make_unique<fs::DirectoryEntry>();
        R_UNLESS(entry != nullptr, fs::ResultAllocationMemoryFailedInLocalFileSystemA());
        while (true) {
            s64 count;
            R_TRY(dir->Read(std::addressof(count), entry.get(), 1));
            if (count == 0) {
                break;
            }

            fs::Path child;
            R_TRY(child.Initialize(path));
            R_TRY(child.AppendChild(entry->name));
            if (entry->type == fs::DirectoryEntryType_Directory) {
                R_TRY(this->DeleteRecursively(child, false));
            } else {
                R_TRY(this->DoDeleteFile(child));
            }
        }
        dir.reset();

        if (!keep_root) {
            R_TRY(this->DoDeleteDirectory(path));
        }
        R_SUCCEED();
    }

    Result HostFileSystem::DoDeleteDirectoryRecursively(const fs::Path &path) {
        R_RETURN(this->DeleteRecursively(path, false));
    }

    Result HostFileSystem::DoCleanDirectoryRecursively(const fs::Path &path) {
        R_RETURN(this->DeleteRecursively(path, true));
    }

    Result HostFileSystem::Rename(const fs::Path &old_path, const fs::Path &new_path, fs::DirectoryEntryType type) {
        char old_host_path[fs::EntryNameLengthMax + 1];
        char new_host_path[fs::EntryNameLengthMax + 1];
        R_TRY(this->MakeWritablePath(old_host_path, sizeof(old_host_path), old_path));
        R_TRY(this->MakeWritablePath(new_host_path, sizeof(new_host_path), new_path));
        R_TRY(this->EnsureType(old_path, type));
        /* A change of case only is the same entry on the host. */
        if (util::Strnicmp(old_host_path, new_host_path, sizeof(old_host_path)) != 0) {
            R_TRY(this->EnsureNotFound(new_path));
        }
        R_UNLESS(semihosting::Rename(old_host_path, new_host_path), fs::ResultTargetLocked());
        R_SUCCEED();
    }

    Result HostFileSystem::DoRenameFile(const fs::Path &old_path, const fs::Path &new_path) {
        R_RETURN(this->Rename(old_path, new_path, fs::DirectoryEntryType_File));
    }

    Result HostFileSystem::DoRenameDirectory(const fs::Path &old_path, const fs::Path &new_path) {
        R_RETURN(this->Rename(old_path, new_path, fs::DirectoryEntryType_Directory));
    }

    /* The sizes of a card, not of the host's disk. */
    Result HostFileSystem::DoGetFreeSpaceSize(s64 *out, const fs::Path &path) {
        AMS_UNUSED(path);
        *out = m_writable ? 32_GB : 0;
        R_SUCCEED();
    }

    Result HostFileSystem::DoGetTotalSpaceSize(s64 *out, const fs::Path &path) {
        AMS_UNUSED(path);
        *out = 64_GB;
        R_SUCCEED();
    }

}
