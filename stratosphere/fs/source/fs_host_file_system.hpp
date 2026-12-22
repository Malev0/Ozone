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
#pragma once
#include <stratosphere.hpp>

namespace ams::fs::emu {

    /* [NOT STOCK] File system over a directory on the host, reached through semihosting. */
    /* What the host changes in it shows at the next open or listing. Only the SD card is */
    /* writable.                                                                          */
    class HostFileSystem final : public fs::fsa::IFileSystem, public fs::impl::Newable {
        private:
            char m_root[fs::EntryNameLengthMax + 1];
            bool m_writable;
        public:
            explicit HostFileSystem(const char *root, bool writable = false);

            const char *GetRoot() const { return m_root; }
        private:
            bool MakeHostPath(char *dst, size_t dst_size, const fs::Path &path) const;
            Result MakeWritablePath(char *dst, size_t dst_size, const fs::Path &path) const;
            Result EnsureNotFound(const fs::Path &path);
            Result EnsureType(const fs::Path &path, fs::DirectoryEntryType wanted);
            Result DeleteRecursively(const fs::Path &path, bool keep_root);
            Result Rename(const fs::Path &old_path, const fs::Path &new_path, fs::DirectoryEntryType type);
        private:
            virtual Result DoCreateFile(const fs::Path &path, s64 size, int flags) override;
            virtual Result DoDeleteFile(const fs::Path &path) override;
            virtual Result DoCreateDirectory(const fs::Path &path) override;
            virtual Result DoDeleteDirectory(const fs::Path &path) override;
            virtual Result DoDeleteDirectoryRecursively(const fs::Path &path) override;
            virtual Result DoRenameFile(const fs::Path &old_path, const fs::Path &new_path) override;
            virtual Result DoRenameDirectory(const fs::Path &old_path, const fs::Path &new_path) override;
            virtual Result DoGetEntryType(fs::DirectoryEntryType *out, const fs::Path &path) override;
            virtual Result DoOpenFile(std::unique_ptr<fs::fsa::IFile> *out_file, const fs::Path &path, fs::OpenMode mode) override;
            virtual Result DoOpenDirectory(std::unique_ptr<fs::fsa::IDirectory> *out_dir, const fs::Path &path, fs::OpenDirectoryMode mode) override;
            virtual Result DoCommit() override;
            virtual Result DoCleanDirectoryRecursively(const fs::Path &path) override;
            virtual Result DoGetFreeSpaceSize(s64 *out, const fs::Path &path) override;
            virtual Result DoGetTotalSpaceSize(s64 *out, const fs::Path &path) override;
            virtual Result DoGetFileTimeStampRaw(fs::FileTimeStampRaw *out, const fs::Path &path) override;
    };

    /* [NOT STOCK] A read-only file over one host file, such as the game card image. */
    Result OpenHostFile(std::unique_ptr<fs::fsa::IFile> *out, const char *host_path);

    /* Logs a line to the kernel debug log / QEMU console. */
    void Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

}
