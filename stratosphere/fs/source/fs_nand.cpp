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
#include "fs_nand.hpp"
#include "fs_host_file_system.hpp"
#include "fs_semihosting.hpp"
#include "fatfs/ff.h"
#include "fatfs/diskio.h"

namespace ams::fs::emu {

    namespace {

        constexpr size_t SectorSize = 512;

        /* FatFs volumes, in the order of FF_VOLUME_STRS in fatfs/ffconf.h. */
        struct FatVolumeInfo {
            fs::BisPartitionId id;
            const char *gpt_name;
            const char *volume;
        };

        constexpr FatVolumeInfo FatVolumes[] = {
            { fs::BisPartitionId::CalibrationFile, "PRODINFOF", "prodinfof" },
            { fs::BisPartitionId::SafeMode,        "SAFE",      "safe"      },
            { fs::BisPartitionId::System,          "SYSTEM",    "system"    },
            { fs::BisPartitionId::User,            "USER",      "user"      },
        };
        constexpr size_t NumFatVolumes = util::size(FatVolumes);
        static_assert(NumFatVolumes == FF_VOLUMES);

        constinit s64 g_image_handle = -1;
        constinit u64 g_volume_offset[NumFatVolumes] = {};
        constinit u64 g_volume_size[NumFatVolumes] = {};
        constinit bool g_volume_mounted[NumFatVolumes] = {};
        constinit FATFS g_fatfs[NumFatVolumes] = {};

        /* FatFs is not reentrant here (FF_FS_REENTRANT 0, static LFN buffer): serialize every call. */
        constinit os::SdkRecursiveMutex g_fat_mutex;

        Result ConvertFatResult(FRESULT fr) {
            switch (fr) {
                case FR_OK:                  R_SUCCEED();
                case FR_NO_FILE:
                case FR_NO_PATH:             R_THROW(fs::ResultPathNotFound());
                case FR_EXIST:               R_THROW(fs::ResultPathAlreadyExists());
                case FR_DENIED:              R_THROW(fs::ResultNotEnoughFreeSpaceBisSystem());
                case FR_INVALID_NAME:        R_THROW(fs::ResultInvalidPathFormat());
                case FR_WRITE_PROTECTED:     R_THROW(fs::ResultUnsupportedWriteForReadOnlyFileSystem());
                case FR_TOO_MANY_OPEN_FILES: R_THROW(fs::ResultOpenCountLimit());
                case FR_LOCKED:              R_THROW(fs::ResultTargetLocked());
                default:                     R_THROW(fs::ResultFatFileSystemCorrupted());
            }
        }

        bool ReadImage(u64 offset, void *dst, size_t size) {
            return semihosting::Seek(g_image_handle, offset) && semihosting::Read(g_image_handle, dst, size) == 0;
        }

        bool WriteImage(u64 offset, const void *src, size_t size) {
            return semihosting::Seek(g_image_handle, offset) && semihosting::Write(g_image_handle, src, size) == 0;
        }

        void ReadPartitionTable() {
            u8 header[SectorSize];
            AMS_ABORT_UNLESS(ReadImage(1 * SectorSize, header, sizeof(header)));
            AMS_ABORT_UNLESS(std::memcmp(header, "EFI PART", 8) == 0);

            u64 entries_lba;
            u32 num_entries, entry_size;
            std::memcpy(std::addressof(entries_lba), header + 72, sizeof(entries_lba));
            std::memcpy(std::addressof(num_entries), header + 80, sizeof(num_entries));
            std::memcpy(std::addressof(entry_size),  header + 84, sizeof(entry_size));
            AMS_ABORT_UNLESS(entry_size == 128 && num_entries <= 128);

            u8 entry[128];
            for (u32 i = 0; i < num_entries; ++i) {
                AMS_ABORT_UNLESS(ReadImage(entries_lba * SectorSize + i * entry_size, entry, sizeof(entry)));

                u64 first, last;
                std::memcpy(std::addressof(first), entry + 32, sizeof(first));
                std::memcpy(std::addressof(last),  entry + 40, sizeof(last));
                if (first == 0) {
                    continue;
                }

                /* Partition names are UTF-16; ours are ASCII. */
                char name[37] = {};
                for (size_t c = 0; c < 36; ++c) {
                    name[c] = static_cast<char>(entry[56 + 2 * c]);
                }

                for (size_t v = 0; v < NumFatVolumes; ++v) {
                    if (std::strcmp(name, FatVolumes[v].gpt_name) == 0) {
                        g_volume_offset[v] = first * SectorSize;
                        g_volume_size[v]   = (last - first + 1) * SectorSize;
                        Log("[fs] NAND partition %s: offset 0x%lx, size 0x%lx\n", name, g_volume_offset[v], g_volume_size[v]);
                    }
                }
            }
        }

        int FindVolume(fs::BisPartitionId id) {
            for (size_t v = 0; v < NumFatVolumes; ++v) {
                if (FatVolumes[v].id == id) {
                    return static_cast<int>(v);
                }
            }
            return -1;
        }

        Result EnsureMounted(int v) {
            std::scoped_lock lk(g_fat_mutex);
            if (!g_volume_mounted[v]) {
                R_UNLESS(g_volume_size[v] != 0, fs::ResultPartitionNotFound());

                char drive[16];
                util::TSNPrintf(drive, sizeof(drive), "%s:", FatVolumes[v].volume);
                R_TRY(ConvertFatResult(f_mount(std::addressof(g_fatfs[v]), drive, 1)));
                g_volume_mounted[v] = true;
            }
            R_SUCCEED();
        }

        class FatFile final : public fs::fsa::IFile, public fs::impl::Newable {
            private:
                FIL m_fil;
                fs::OpenMode m_mode;
            public:
                FatFile(fs::OpenMode mode) : m_fil(), m_mode(mode) { /* ... */ }

                FIL *GetFil() { return std::addressof(m_fil); }

                virtual ~FatFile() {
                    std::scoped_lock lk(g_fat_mutex);
                    f_close(std::addressof(m_fil));
                }
            private:
                virtual Result DoRead(size_t *out, s64 offset, void *buffer, size_t size, const fs::ReadOption &option) override {
                    size_t read_size = 0;
                    R_TRY(this->DryRead(std::addressof(read_size), offset, size, option, m_mode));

                    std::scoped_lock lk(g_fat_mutex);
                    R_TRY(ConvertFatResult(f_lseek(std::addressof(m_fil), offset)));
                    UINT br = 0;
                    R_TRY(ConvertFatResult(f_read(std::addressof(m_fil), buffer, read_size, std::addressof(br))));
                    *out = br;
                    R_SUCCEED();
                }

                virtual Result DoGetSize(s64 *out) override {
                    std::scoped_lock lk(g_fat_mutex);
                    *out = f_size(std::addressof(m_fil));
                    R_SUCCEED();
                }

                virtual Result DoFlush() override {
                    std::scoped_lock lk(g_fat_mutex);
                    R_RETURN(ConvertFatResult(f_sync(std::addressof(m_fil))));
                }

                virtual Result DoWrite(s64 offset, const void *buffer, size_t size, const fs::WriteOption &option) override {
                    bool needs_append = false;
                    R_TRY(this->DryWrite(std::addressof(needs_append), offset, size, option, m_mode));

                    std::scoped_lock lk(g_fat_mutex);
                    R_TRY(ConvertFatResult(f_lseek(std::addressof(m_fil), offset)));
                    UINT bw = 0;
                    R_TRY(ConvertFatResult(f_write(std::addressof(m_fil), buffer, size, std::addressof(bw))));
                    R_UNLESS(bw == size, fs::ResultNotEnoughFreeSpaceBisSystem());

                    if (option.HasFlushFlag()) {
                        R_TRY(ConvertFatResult(f_sync(std::addressof(m_fil))));
                    }
                    R_SUCCEED();
                }

                virtual Result DoSetSize(s64 size) override {
                    R_TRY(this->DrySetSize(size, m_mode));

                    std::scoped_lock lk(g_fat_mutex);
                    const s64 cur = f_size(std::addressof(m_fil));
                    if (size < cur) {
                        R_TRY(ConvertFatResult(f_lseek(std::addressof(m_fil), size)));
                        R_TRY(ConvertFatResult(f_truncate(std::addressof(m_fil))));
                    } else if (size > cur) {
                        /* Seeking past the end extends the file; the gap reads as zero only once written, */
                        /* so write zeros to match the console's FAT driver.                                 */
                        R_TRY(ConvertFatResult(f_lseek(std::addressof(m_fil), cur)));
                        static constinit u8 s_zero[0x1000] = {};
                        s64 remaining = size - cur;
                        while (remaining > 0) {
                            const UINT chunk = static_cast<UINT>(std::min<s64>(remaining, sizeof(s_zero)));
                            UINT bw = 0;
                            R_TRY(ConvertFatResult(f_write(std::addressof(m_fil), s_zero, chunk, std::addressof(bw))));
                            R_UNLESS(bw == chunk, fs::ResultNotEnoughFreeSpaceBisSystem());
                            remaining -= chunk;
                        }
                    }
                    R_SUCCEED();
                }

                virtual Result DoOperateRange(void *dst, size_t dst_size, fs::OperationId op_id, s64 offset, s64 size, const void *src, size_t src_size) override {
                    AMS_UNUSED(dst, dst_size, offset, size, src, src_size);
                    R_UNLESS(op_id == fs::OperationId::Invalidate, fs::ResultUnsupportedOperateRangeForFileServiceObjectAdapter());
                    R_SUCCEED();
                }
            public:
                virtual sf::cmif::DomainObjectId GetDomainObjectId() const override {
                    return sf::cmif::InvalidDomainObjectId;
                }
        };

        class NandImageFile final : public fs::fsa::IFile, public fs::impl::Newable {
            private:
                s64 m_size;
            public:
                explicit NandImageFile(s64 size) : m_size(size) { /* ... */ }
            private:
                virtual Result DoRead(size_t *out, s64 offset, void *buffer, size_t size, const fs::ReadOption &option) override {
                    size_t read_size = 0;
                    R_TRY(this->DryRead(std::addressof(read_size), offset, size, option, fs::OpenMode_Read));

                    if (read_size > 0) {
                        /* The FAT volumes seek and read through the same handle. */
                        std::scoped_lock lk(g_fat_mutex);
                        R_UNLESS(ReadImage(offset, buffer, read_size), fs::ResultUnexpectedInLocalFileSystemE());
                    }
                    *out = read_size;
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

        class FatDirectory final : public fs::fsa::IDirectory, public fs::impl::Newable {
            private:
                DIR m_dir;
                fs::OpenDirectoryMode m_mode;
                char m_path[fs::EntryNameLengthMax + 1];
            public:
                FatDirectory(fs::OpenDirectoryMode mode) : m_dir(), m_mode(mode), m_path() { /* ... */ }

                DIR *GetDir() { return std::addressof(m_dir); }
                char *GetPathBuffer() { return m_path; }

                virtual ~FatDirectory() {
                    std::scoped_lock lk(g_fat_mutex);
                    f_closedir(std::addressof(m_dir));
                }
            private:
                bool IsWanted(const FILINFO &info) const {
                    const bool is_dir = (info.fattrib & AM_DIR) != 0;
                    return is_dir ? (m_mode & fs::OpenDirectoryMode_Directory) != 0 : (m_mode & fs::OpenDirectoryMode_File) != 0;
                }

                virtual Result DoRead(s64 *out_count, fs::DirectoryEntry *out_entries, s64 max_entries) override {
                    std::scoped_lock lk(g_fat_mutex);
                    s64 count = 0;
                    while (count < max_entries) {
                        FILINFO info;
                        R_TRY(ConvertFatResult(f_readdir(std::addressof(m_dir), std::addressof(info))));
                        if (info.fname[0] == 0) {
                            break;
                        }
                        if (!this->IsWanted(info)) {
                            continue;
                        }

                        auto &entry = out_entries[count++];
                        std::memset(std::addressof(entry), 0, sizeof(entry));
                        util::Strlcpy(entry.name, info.fname, sizeof(entry.name));
                        entry.type      = (info.fattrib & AM_DIR) ? fs::DirectoryEntryType_Directory : fs::DirectoryEntryType_File;
                        entry.file_size = (info.fattrib & AM_DIR) ? 0 : info.fsize;
                    }
                    *out_count = count;
                    R_SUCCEED();
                }

                virtual Result DoGetEntryCount(s64 *out) override {
                    std::scoped_lock lk(g_fat_mutex);
                    DIR dir;
                    R_TRY(ConvertFatResult(f_opendir(std::addressof(dir), m_path)));
                    ON_SCOPE_EXIT { f_closedir(std::addressof(dir)); };

                    s64 count = 0;
                    while (true) {
                        FILINFO info;
                        R_TRY(ConvertFatResult(f_readdir(std::addressof(dir), std::addressof(info))));
                        if (info.fname[0] == 0) {
                            break;
                        }
                        if (this->IsWanted(info)) {
                            ++count;
                        }
                    }
                    *out = count;
                    R_SUCCEED();
                }
            public:
                virtual sf::cmif::DomainObjectId GetDomainObjectId() const override {
                    return sf::cmif::InvalidDomainObjectId;
                }
        };

        class FatFileSystem final : public fs::fsa::IFileSystem, public fs::impl::Newable {
            private:
                int m_volume;
            public:
                explicit FatFileSystem(int volume) : m_volume(volume) { /* ... */ }
            private:
                Result MakeFatPath(char *dst, size_t dst_size, const fs::Path &path) const {
                    const int len = util::TSNPrintf(dst, dst_size, "%s:%s", FatVolumes[m_volume].volume, path.GetString());
                    R_UNLESS(len >= 0 && static_cast<size_t>(len) < dst_size, fs::ResultTooLongPath());
                    R_SUCCEED();
                }

                static bool IsRoot(const fs::Path &path) {
                    const char *str = path.GetString();
                    return str[0] == 0 || (str[0] == '/' && str[1] == 0);
                }

                Result DeleteDirectoryContents(char *path, size_t path_size) {
                    /* path is a FatFs path in a buffer we may extend; it is restored before returning. */
                    const size_t base_len = std::strlen(path);

                    DIR dir;
                    R_TRY(ConvertFatResult(f_opendir(std::addressof(dir), path)));
                    ON_SCOPE_EXIT { f_closedir(std::addressof(dir)); };

                    while (true) {
                        FILINFO info;
                        R_TRY(ConvertFatResult(f_readdir(std::addressof(dir), std::addressof(info))));
                        if (info.fname[0] == 0) {
                            break;
                        }

                        const int len = util::TSNPrintf(path + base_len, path_size - base_len, "/%s", info.fname);
                        R_UNLESS(len >= 0 && base_len + len < path_size, fs::ResultTooLongPath());
                        ON_SCOPE_EXIT { path[base_len] = 0; };

                        if (info.fattrib & AM_DIR) {
                            R_TRY(this->DeleteDirectoryContents(path, path_size));
                        }
                        R_TRY(ConvertFatResult(f_unlink(path)));
                    }
                    R_SUCCEED();
                }

                virtual Result DoCreateFile(const fs::Path &path, s64 size, int flags) override {
                    AMS_UNUSED(flags);
                    char fat_path[fs::EntryNameLengthMax + 1];
                    R_TRY(this->MakeFatPath(fat_path, sizeof(fat_path), path));

                    std::scoped_lock lk(g_fat_mutex);
                    FatFile file(fs::OpenMode_ReadWrite);
                    R_TRY(ConvertFatResult(f_open(file.GetFil(), fat_path, FA_CREATE_NEW | FA_WRITE | FA_READ)));
                    if (size > 0) {
                        R_TRY(static_cast<fs::fsa::IFile &>(file).SetSize(size));
                    }
                    R_SUCCEED();
                }

                virtual Result DoDeleteFile(const fs::Path &path) override {
                    char fat_path[fs::EntryNameLengthMax + 1];
                    R_TRY(this->MakeFatPath(fat_path, sizeof(fat_path), path));

                    std::scoped_lock lk(g_fat_mutex);
                    FILINFO info;
                    R_TRY(ConvertFatResult(f_stat(fat_path, std::addressof(info))));
                    R_UNLESS((info.fattrib & AM_DIR) == 0, fs::ResultPathNotFound());
                    R_RETURN(ConvertFatResult(f_unlink(fat_path)));
                }

                virtual Result DoCreateDirectory(const fs::Path &path) override {
                    char fat_path[fs::EntryNameLengthMax + 1];
                    R_TRY(this->MakeFatPath(fat_path, sizeof(fat_path), path));

                    std::scoped_lock lk(g_fat_mutex);
                    R_RETURN(ConvertFatResult(f_mkdir(fat_path)));
                }

                virtual Result DoDeleteDirectory(const fs::Path &path) override {
                    char fat_path[fs::EntryNameLengthMax + 1];
                    R_TRY(this->MakeFatPath(fat_path, sizeof(fat_path), path));

                    std::scoped_lock lk(g_fat_mutex);
                    FILINFO info;
                    R_TRY(ConvertFatResult(f_stat(fat_path, std::addressof(info))));
                    R_UNLESS((info.fattrib & AM_DIR) != 0, fs::ResultPathNotFound());

                    const FRESULT fr = f_unlink(fat_path);
                    R_UNLESS(fr != FR_DENIED, fs::ResultDirectoryNotEmpty());
                    R_RETURN(ConvertFatResult(fr));
                }

                virtual Result DoDeleteDirectoryRecursively(const fs::Path &path) override {
                    char fat_path[fs::EntryNameLengthMax + 1];
                    R_TRY(this->MakeFatPath(fat_path, sizeof(fat_path), path));

                    std::scoped_lock lk(g_fat_mutex);
                    R_TRY(this->DeleteDirectoryContents(fat_path, sizeof(fat_path)));
                    R_RETURN(ConvertFatResult(f_unlink(fat_path)));
                }

                virtual Result DoCleanDirectoryRecursively(const fs::Path &path) override {
                    char fat_path[fs::EntryNameLengthMax + 1];
                    R_TRY(this->MakeFatPath(fat_path, sizeof(fat_path), path));

                    std::scoped_lock lk(g_fat_mutex);
                    R_RETURN(this->DeleteDirectoryContents(fat_path, sizeof(fat_path)));
                }

                virtual Result DoRenameFile(const fs::Path &old_path, const fs::Path &new_path) override {
                    char old_fat[fs::EntryNameLengthMax + 1], new_fat[fs::EntryNameLengthMax + 1];
                    R_TRY(this->MakeFatPath(old_fat, sizeof(old_fat), old_path));
                    R_TRY(this->MakeFatPath(new_fat, sizeof(new_fat), new_path));

                    std::scoped_lock lk(g_fat_mutex);
                    /* f_rename takes the destination without a drive prefix. */
                    R_RETURN(ConvertFatResult(f_rename(old_fat, new_path.GetString())));
                }

                virtual Result DoRenameDirectory(const fs::Path &old_path, const fs::Path &new_path) override {
                    R_RETURN(this->DoRenameFile(old_path, new_path));
                }

                virtual Result DoGetEntryType(fs::DirectoryEntryType *out, const fs::Path &path) override {
                    if (IsRoot(path)) {
                        *out = fs::DirectoryEntryType_Directory;
                        R_SUCCEED();
                    }

                    char fat_path[fs::EntryNameLengthMax + 1];
                    R_TRY(this->MakeFatPath(fat_path, sizeof(fat_path), path));

                    std::scoped_lock lk(g_fat_mutex);
                    FILINFO info;
                    R_TRY(ConvertFatResult(f_stat(fat_path, std::addressof(info))));
                    *out = (info.fattrib & AM_DIR) ? fs::DirectoryEntryType_Directory : fs::DirectoryEntryType_File;
                    R_SUCCEED();
                }

                virtual Result DoOpenFile(std::unique_ptr<fs::fsa::IFile> *out_file, const fs::Path &path, fs::OpenMode mode) override {
                    char fat_path[fs::EntryNameLengthMax + 1];
                    R_TRY(this->MakeFatPath(fat_path, sizeof(fat_path), path));

                    auto file = std::make_unique<FatFile>(mode);
                    R_UNLESS(file != nullptr, fs::ResultAllocationMemoryFailedInFatFileSystemA());

                    std::scoped_lock lk(g_fat_mutex);
                    BYTE fat_mode = FA_OPEN_EXISTING;
                    if (mode & fs::OpenMode_Read)  { fat_mode |= FA_READ; }
                    if (mode & fs::OpenMode_Write) { fat_mode |= FA_WRITE; }
                    R_TRY(ConvertFatResult(f_open(file->GetFil(), fat_path, fat_mode)));

                    *out_file = std::move(file);
                    R_SUCCEED();
                }

                virtual Result DoOpenDirectory(std::unique_ptr<fs::fsa::IDirectory> *out_dir, const fs::Path &path, fs::OpenDirectoryMode mode) override {
                    auto dir = std::make_unique<FatDirectory>(mode);
                    R_UNLESS(dir != nullptr, fs::ResultAllocationMemoryFailedInFatFileSystemA());
                    R_TRY(this->MakeFatPath(dir->GetPathBuffer(), fs::EntryNameLengthMax + 1, path));

                    std::scoped_lock lk(g_fat_mutex);
                    R_TRY(ConvertFatResult(f_opendir(dir->GetDir(), dir->GetPathBuffer())));

                    *out_dir = std::move(dir);
                    R_SUCCEED();
                }

                virtual Result DoQueryEntry(char *dst, size_t dst_size, const char *src, size_t src_size, fs::fsa::QueryId query, const fs::Path &path) override {
                    AMS_UNUSED(src, src_size);

                    /* Concatenation files are directories with the archive attribute (see fssystem::ConcatenationFileSystem). */
                    R_UNLESS(query == fs::fsa::QueryId::SetConcatenationFileAttribute || query == fs::fsa::QueryId::IsConcatenationFile, fs::ResultNotImplemented());

                    char fat_path[fs::EntryNameLengthMax + 1];
                    R_TRY(this->MakeFatPath(fat_path, sizeof(fat_path), path));

                    std::scoped_lock lk(g_fat_mutex);
                    FILINFO info;
                    R_TRY(ConvertFatResult(f_stat(fat_path, std::addressof(info))));
                    R_UNLESS((info.fattrib & AM_DIR) != 0, fs::ResultPathNotFound());

                    if (query == fs::fsa::QueryId::IsConcatenationFile) {
                        R_UNLESS(dst != nullptr && dst_size >= 1, fs::ResultInvalidArgument());
                        dst[0] = (info.fattrib & AM_ARC) ? 1 : 0;
                        R_SUCCEED();
                    }

                    R_RETURN(ConvertFatResult(f_chmod(fat_path, AM_ARC, AM_ARC)));
                }

                virtual Result DoCommit() override {
                    R_SUCCEED();
                }

                virtual Result DoGetFreeSpaceSize(s64 *out, const fs::Path &path) override {
                    AMS_UNUSED(path);
                    char drive[16];
                    util::TSNPrintf(drive, sizeof(drive), "%s:", FatVolumes[m_volume].volume);

                    std::scoped_lock lk(g_fat_mutex);
                    DWORD free_clusters = 0;
                    FATFS *fatfs = nullptr;
                    R_TRY(ConvertFatResult(f_getfree(drive, std::addressof(free_clusters), std::addressof(fatfs))));
                    *out = static_cast<s64>(free_clusters) * fatfs->csize * SectorSize;
                    R_SUCCEED();
                }

                virtual Result DoGetTotalSpaceSize(s64 *out, const fs::Path &path) override {
                    AMS_UNUSED(path);
                    std::scoped_lock lk(g_fat_mutex);
                    const FATFS &fatfs = g_fatfs[m_volume];
                    *out = static_cast<s64>(fatfs.n_fatent - 2) * fatfs.csize * SectorSize;
                    R_SUCCEED();
                }
        };

    }

    void InitializeNand(const char *image_path) {
        if (image_path == nullptr || image_path[0] == 0) {
            Log("[fs] no NAND image configured; BIS partitions are unavailable\n");
            return;
        }

        g_image_handle = semihosting::Open(image_path, semihosting::OpenMode_ReadWriteBinary);
        if (g_image_handle < 0) {
            Log("[fs] could not open NAND image %s; BIS partitions are unavailable\n", image_path);
            return;
        }

        Log("[fs] NAND image: %s\n", image_path);
        ReadPartitionTable();
    }

    bool IsNandAvailable() {
        return g_image_handle >= 0;
    }

    Result OpenNandImageFile(std::unique_ptr<fs::fsa::IFile> *out) {
        R_UNLESS(IsNandAvailable(), fs::ResultPartitionNotFound());

        const s64 size = semihosting::GetLength(g_image_handle);
        R_UNLESS(size > 0, fs::ResultPartitionNotFound());

        auto file = std::make_unique<NandImageFile>(size);
        R_UNLESS(file != nullptr, fs::ResultAllocationMemoryFailedInFatFileSystemA());
        *out = std::move(file);
        R_SUCCEED();
    }

    Result OpenBisFileSystem(std::shared_ptr<fs::fsa::IFileSystem> *out, fs::BisPartitionId id) {
        R_UNLESS(IsNandAvailable(), fs::ResultPartitionNotFound());

        const int v = FindVolume(id);
        R_UNLESS(v >= 0, fs::ResultInvalidArgument());
        R_TRY(EnsureMounted(v));

        auto fs = fssystem::AllocateShared<FatFileSystem>(v);
        R_UNLESS(fs != nullptr, fs::ResultAllocationMemoryFailedInFatFileSystemA());
        *out = std::move(fs);
        R_SUCCEED();
    }

}

/* FatFs disk layer: volume N is the partition at g_volume_offset[N] in the NAND image. */
extern "C" {

    DSTATUS disk_initialize(BYTE pdrv) {
        return pdrv < ams::fs::emu::NumFatVolumes && ams::fs::emu::IsNandAvailable() ? 0 : STA_NOINIT;
    }

    DSTATUS disk_status(BYTE pdrv) {
        return disk_initialize(pdrv);
    }

    DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count) {
        using namespace ams::fs::emu;
        if (pdrv >= NumFatVolumes) {
            return RES_PARERR;
        }
        return ReadImage(g_volume_offset[pdrv] + static_cast<u64>(sector) * SectorSize, buff, count * SectorSize) ? RES_OK : RES_ERROR;
    }

    DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count) {
        using namespace ams::fs::emu;
        if (pdrv >= NumFatVolumes) {
            return RES_PARERR;
        }
        return WriteImage(g_volume_offset[pdrv] + static_cast<u64>(sector) * SectorSize, buff, count * SectorSize) ? RES_OK : RES_ERROR;
    }

    DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff) {
        using namespace ams::fs::emu;
        if (pdrv >= NumFatVolumes) {
            return RES_PARERR;
        }
        switch (cmd) {
            case CTRL_SYNC:        return RES_OK;
            case GET_SECTOR_COUNT: *static_cast<LBA_t *>(buff) = g_volume_size[pdrv] / SectorSize; return RES_OK;
            case GET_SECTOR_SIZE:  *static_cast<WORD *>(buff) = SectorSize; return RES_OK;
            case GET_BLOCK_SIZE:   *static_cast<DWORD *>(buff) = 1; return RES_OK;
            default:               return RES_PARERR;
        }
    }

}
