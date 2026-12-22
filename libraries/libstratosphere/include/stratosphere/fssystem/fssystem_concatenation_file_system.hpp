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
#include <vapours.hpp>
#include <stratosphere/fs/fs_common.hpp>
#include <stratosphere/fs/fs_path.hpp>
#include <stratosphere/fs/fs_memory_management.hpp>
#include <stratosphere/fs/fsa/fs_ifilesystem.hpp>

namespace ams::fssystem {

    /* Presents a directory with the archive attribute as one file, for the FAT file systems that */
    /* cannot hold files of 4 GiB or more (the console's content storage uses this on BIS User,   */
    /* SD card and System). The directory holds the parts "00", "01", ... of SplitSize bytes each, */
    /* the last one shorter. The base file system tells whether a directory carries the attribute  */
    /* through fsa::QueryId::IsConcatenationFile, and sets it through SetConcatenationFileAttribute. */
    class ConcatenationFileSystem : public fs::fsa::IFileSystem, public fs::impl::Newable {
        NON_COPYABLE(ConcatenationFileSystem);
        NON_MOVEABLE(ConcatenationFileSystem);
        public:
            static constexpr s64 DefaultSplitSize = 0xFFFF0000;
            static constexpr int PartCountMax     = 100;
        private:
            std::shared_ptr<fs::fsa::IFileSystem> m_base_fs;
            s64 m_split_size;
        public:
            explicit ConcatenationFileSystem(std::shared_ptr<fs::fsa::IFileSystem> base_fs, s64 split_size = DefaultSplitSize) : m_base_fs(std::move(base_fs)), m_split_size(split_size) { /* ... */ }
        public:
            Result IsConcatenationFile(bool *out, const fs::Path &path);
            Result GetPartPath(fs::Path *out, const fs::Path &path, int index);
            Result CountParts(int *out, const fs::Path &path);
            Result GetContentSize(s64 *out, const fs::Path &path);
            Result OpenBaseDirectory(std::unique_ptr<fs::fsa::IDirectory> *out, const fs::Path &path);
        public:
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
            virtual Result DoGetFreeSpaceSize(s64 *out, const fs::Path &path) override;
            virtual Result DoGetTotalSpaceSize(s64 *out, const fs::Path &path) override;
            virtual Result DoCleanDirectoryRecursively(const fs::Path &path) override;
            virtual Result DoGetFileTimeStampRaw(fs::FileTimeStampRaw *out, const fs::Path &path) override;
            virtual Result DoQueryEntry(char *dst, size_t dst_size, const char *src, size_t src_size, fs::fsa::QueryId query, const fs::Path &path) override;
    };

}
