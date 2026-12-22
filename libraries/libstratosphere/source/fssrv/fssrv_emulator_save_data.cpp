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
#include "fssrv_emulator_save_data.hpp"

namespace ams::fssrv::emu {

    namespace {

        constexpr fs::SaveDataSpaceId SearchOrder[] = {
            fs::SaveDataSpaceId::System,
            fs::SaveDataSpaceId::User,
            fs::SaveDataSpaceId::SafeMode,
            fs::SaveDataSpaceId::Temporary,
            fs::SaveDataSpaceId::SdUser,
        };

        /* Creating saves picks a free id, so only one may be created at a time. */
        constinit os::SdkRecursiveMutex g_create_mutex;

        constexpr bool HasFixedId(const fs::SaveDataAttribute &attribute) {
            return attribute.type == fs::SaveDataType::System || attribute.type == fs::SaveDataType::SystemBcat;
        }

        Result OpenSubDirectory(std::shared_ptr<fs::fsa::IFileSystem> *out, std::shared_ptr<fs::fsa::IFileSystem> &&base, const char *dir) {
            fs::Path path;
            R_TRY(path.InitializeWithNormalization(dir));
            R_TRY(fssystem::EnsureDirectory(base.get(), path));

            auto subdir_fs = fssystem::AllocateShared<fssystem::SubDirectoryFileSystem>(std::move(base));
            R_UNLESS(subdir_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
            R_TRY(subdir_fs->Initialize(path));
            *out = std::move(subdir_fs);
            R_SUCCEED();
        }

        Result GetBisPartition(fs::BisPartitionId *out, fs::SaveDataSpaceId space_id) {
            switch (space_id) {
                case fs::SaveDataSpaceId::System:
                case fs::SaveDataSpaceId::ProperSystem:
                    *out = fs::BisPartitionId::System;
                    R_SUCCEED();
                case fs::SaveDataSpaceId::User:
                case fs::SaveDataSpaceId::Temporary:
                    *out = fs::BisPartitionId::User;
                    R_SUCCEED();
                case fs::SaveDataSpaceId::SafeMode:
                    *out = fs::BisPartitionId::SafeMode;
                    R_SUCCEED();
                default:
                    R_THROW(fs::ResultInvalidSaveDataSpaceId());
            }
        }

        Result OpenSpaceFileSystem(std::shared_ptr<fs::fsa::IFileSystem> *out, fs::SaveDataSpaceId space_id) {
            auto *source = GetContentSource();
            R_UNLESS(source != nullptr, fs::ResultPartitionNotFound());

            std::shared_ptr<fs::fsa::IFileSystem> base;
            if (space_id == fs::SaveDataSpaceId::SdSystem || space_id == fs::SaveDataSpaceId::SdUser) {
                R_TRY(source->OpenSdCardFileSystem(std::addressof(base)));
                R_RETURN(OpenSubDirectory(out, std::move(base), "/Nintendo"));
            }

            fs::BisPartitionId partition;
            R_TRY(GetBisPartition(std::addressof(partition), space_id));
            R_TRY(source->OpenBisFileSystem(std::addressof(base), partition));
            if (space_id == fs::SaveDataSpaceId::Temporary) {
                R_RETURN(OpenSubDirectory(out, std::move(base), "/temp"));
            }
            *out = std::move(base);
            R_SUCCEED();
        }

        struct Paths {
            char save[0x30];
            char meta_dir[0x30];
            char extra[0x40];

            explicit Paths(fs::SaveDataId id) {
                util::TSNPrintf(save,     sizeof(save),     "/save/%016" PRIx64, id);
                util::TSNPrintf(meta_dir, sizeof(meta_dir), "/saveMeta/%016" PRIx64, id);
                util::TSNPrintf(extra,    sizeof(extra),    "/saveMeta/%016" PRIx64 "/extradata", id);
            }
        };

        Result MakePath(fs::Path *out, const char *str) {
            R_RETURN(out->InitializeWithNormalization(str));
        }

        Result EnsureDirectory(fs::fsa::IFileSystem *fs, const char *str) {
            fs::Path path;
            R_TRY(MakePath(std::addressof(path), str));
            R_RETURN(fssystem::EnsureDirectory(fs, path));
        }

        Result ReadExtraData(fs::SaveDataExtraData *out, fs::fsa::IFileSystem *fs, fs::SaveDataId save_id) {
            const Paths paths(save_id);
            fs::Path path;
            R_TRY(MakePath(std::addressof(path), paths.extra));

            std::unique_ptr<fs::fsa::IFile> file;
            R_TRY_CATCH(fs->OpenFile(std::addressof(file), path, fs::OpenMode_Read)) {
                R_CONVERT(fs::ResultPathNotFound, fs::ResultTargetNotFound())
            } R_END_TRY_CATCH;

            size_t read_size = 0;
            R_TRY(file->Read(std::addressof(read_size), 0, out, sizeof(*out), fs::ReadOption::None));
            R_UNLESS(read_size == sizeof(*out), fs::ResultSaveDataCorrupted());
            R_SUCCEED();
        }

        Result WriteExtraData(fs::fsa::IFileSystem *fs, fs::SaveDataId save_id, const fs::SaveDataExtraData &extra_data) {
            const Paths paths(save_id);
            fs::Path path;
            R_TRY(MakePath(std::addressof(path), paths.extra));

            std::unique_ptr<fs::fsa::IFile> file;
            R_TRY_CATCH(fs->OpenFile(std::addressof(file), path, fs::OpenMode_Write)) {
                R_CONVERT(fs::ResultPathNotFound, fs::ResultTargetNotFound())
            } R_END_TRY_CATCH;

            R_RETURN(file->Write(0, std::addressof(extra_data), sizeof(extra_data), fs::WriteOption::Flush));
        }

        /* Looks through a space's saves for one with this attribute. Also gives the first unused id. */
        Result FindId(bool *out_found, fs::SaveDataId *out, fs::SaveDataId *out_free, fs::fsa::IFileSystem *fs, const fs::SaveDataAttribute &attribute) {
            *out_found = false;
            *out_free  = 1;

            fs::Path dir_path;
            R_TRY(MakePath(std::addressof(dir_path), "/save"));

            std::unique_ptr<fs::fsa::IDirectory> dir;
            R_TRY_CATCH(fs->OpenDirectory(std::addressof(dir), dir_path, fs::OpenDirectoryMode_Directory)) {
                R_CATCH(fs::ResultPathNotFound) { R_SUCCEED(); }
            } R_END_TRY_CATCH;

            while (true) {
                fs::DirectoryEntry entry;
                s64 read = 0;
                R_TRY(dir->Read(std::addressof(read), std::addressof(entry), 1));
                R_SUCCEED_IF(read == 0);

                char *end = nullptr;
                const fs::SaveDataId id = std::strtoull(entry.name, std::addressof(end), 16);
                /* Fixed ids have the top bit set. */
                if (end == entry.name || *end != '\x00' || (id >> 63) != 0) {
                    continue;
                }
                *out_free = std::max(*out_free, id + 1);

                fs::SaveDataExtraData extra;
                if (R_SUCCEEDED(ReadExtraData(std::addressof(extra), fs, id)) && extra.attr == attribute) {
                    *out_found = true;
                    *out       = id;
                }
            }
        }

        Result ResolveId(fs::SaveDataId *out, fs::fsa::IFileSystem *fs, const fs::SaveDataAttribute &attribute) {
            if (HasFixedId(attribute)) {
                *out = attribute.system_save_data_id;
                R_SUCCEED();
            }

            bool found;
            fs::SaveDataId free_id;
            R_TRY(FindId(std::addressof(found), out, std::addressof(free_id), fs, attribute));
            R_UNLESS(found, fs::ResultTargetNotFound());
            R_SUCCEED();
        }

    }

    Result GetSaveDataId(fs::SaveDataId *out, fs::SaveDataSpaceId space_id, const fs::SaveDataAttribute &attribute) {
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(OpenSpaceFileSystem(std::addressof(fs), space_id));
        R_RETURN(ResolveId(out, fs.get(), attribute));
    }

    Result OpenSaveDataMetaDirectory(std::shared_ptr<fs::fsa::IFileSystem> *out, fs::SaveDataSpaceId space_id, const fs::SaveDataAttribute &attribute) {
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(OpenSpaceFileSystem(std::addressof(fs), space_id));

        fs::SaveDataId save_id;
        R_TRY(ResolveId(std::addressof(save_id), fs.get(), attribute));

        /* A save without extra data does not exist. */
        fs::SaveDataExtraData extra;
        R_TRY(ReadExtraData(std::addressof(extra), fs.get(), save_id));

        R_RETURN(OpenSubDirectory(out, std::move(fs), Paths(save_id).meta_dir));
    }

    Result CreateSaveData(const fs::SaveDataAttribute &attribute, const fs::SaveDataCreationInfo &creation_info, const fs::SaveDataMetaInfo &meta_info) {
        AMS_LOG("[fs] CreateSaveData(%016" PRIx64 ", type %u, space %u, size 0x%" PRIx64 ")\n", attribute.program_id.value, static_cast<u32>(attribute.type), static_cast<u32>(creation_info.space_id), creation_info.size);
        std::scoped_lock lk(g_create_mutex);

        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(OpenSpaceFileSystem(std::addressof(fs), creation_info.space_id));

        fs::SaveDataId save_id = attribute.system_save_data_id;
        if (!HasFixedId(attribute)) {
            bool found;
            fs::SaveDataId existing, free_id;
            R_TRY(FindId(std::addressof(found), std::addressof(existing), std::addressof(free_id), fs.get(), attribute));
            R_UNLESS(!found, fs::ResultPathAlreadyExists());
            save_id = free_id;
        }

        const Paths paths(save_id);
        fs::Path save_path;
        R_TRY(MakePath(std::addressof(save_path), paths.save));

        fs::DirectoryEntryType type;
        R_UNLESS(fs->GetEntryType(std::addressof(type), save_path).IsFailure(), fs::ResultPathAlreadyExists());

        R_TRY(EnsureDirectory(fs.get(), "/save"));
        R_TRY(EnsureDirectory(fs.get(), paths.meta_dir));
        R_TRY(fs->CreateDirectory(save_path));

        fs::SaveDataExtraData extra_data = {};
        extra_data.attr           = attribute;
        extra_data.owner_id       = creation_info.owner_id;
        extra_data.flags          = creation_info.flags;
        extra_data.available_size = creation_info.size;
        extra_data.journal_size   = creation_info.journal_size;

        fs::Path extra_path;
        R_TRY(MakePath(std::addressof(extra_path), paths.extra));
        R_TRY(fs->CreateFile(extra_path, sizeof(extra_data), 0));
        R_TRY(WriteExtraData(fs.get(), save_id, extra_data));

        if (meta_info.type != fs::SaveDataMetaType::None && meta_info.size > 0) {
            char meta_file[0x50];
            util::TSNPrintf(meta_file, sizeof(meta_file), "%s/%08x.meta", paths.meta_dir, static_cast<u32>(meta_info.type));

            fs::Path meta_path;
            R_TRY(MakePath(std::addressof(meta_path), meta_file));
            R_TRY(fs->CreateFile(meta_path, meta_info.size, 0));
        }

        R_SUCCEED();
    }

    Result OpenSaveData(std::shared_ptr<fs::fsa::IFileSystem> *out, fs::SaveDataSpaceId space_id, const fs::SaveDataAttribute &attribute) {
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(OpenSpaceFileSystem(std::addressof(fs), space_id));

        ON_RESULT_FAILURE {
            AMS_LOG("[fs] OpenSaveData(%016" PRIx64 ", type %u, space %u) failed\n", attribute.program_id.value, static_cast<u32>(attribute.type), static_cast<u32>(space_id));
        };

        fs::SaveDataId save_id;
        R_TRY(ResolveId(std::addressof(save_id), fs.get(), attribute));

        const Paths paths(save_id);
        fs::Path save_path;
        R_TRY(MakePath(std::addressof(save_path), paths.save));

        fs::DirectoryEntryType type;
        R_TRY_CATCH(fs->GetEntryType(std::addressof(type), save_path)) {
            R_CONVERT(fs::ResultPathNotFound, fs::ResultTargetNotFound())
        } R_END_TRY_CATCH;
        R_UNLESS(type == fs::DirectoryEntryType_Directory, fs::ResultTargetNotFound());

        auto subdir_fs = std::make_unique<fssystem::SubDirectoryFileSystem>(std::move(fs));
        R_UNLESS(subdir_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        R_TRY(subdir_fs->Initialize(save_path));

        auto save_fs = fssystem::AllocateShared<fssystem::DirectorySaveDataFileSystem>(std::move(subdir_fs));
        R_UNLESS(save_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

        /* Saves are journaled: writes become visible to the next mount only after Commit. Temporary ones are not. */
        const bool is_journaled = attribute.type != fs::SaveDataType::Temporary;
        R_TRY(save_fs->Initialize(is_journaled, false, is_journaled));

        *out = std::move(save_fs);
        R_SUCCEED();
    }

    Result DeleteSaveData(fs::SaveDataSpaceId space_id, fs::SaveDataId save_id) {
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(OpenSpaceFileSystem(std::addressof(fs), space_id));

        const Paths paths(save_id);
        fs::Path save_path, meta_path;
        R_TRY(MakePath(std::addressof(save_path), paths.save));
        R_TRY(MakePath(std::addressof(meta_path), paths.meta_dir));

        R_TRY_CATCH(fs->DeleteDirectoryRecursively(save_path)) {
            R_CONVERT(fs::ResultPathNotFound, fs::ResultTargetNotFound())
        } R_END_TRY_CATCH;

        R_TRY_CATCH(fs->DeleteDirectoryRecursively(meta_path)) {
            R_CATCH(fs::ResultPathNotFound) { /* Already gone. */ }
        } R_END_TRY_CATCH;

        R_SUCCEED();
    }

    Result ReadSaveDataExtraData(fs::SaveDataExtraData *out, util::optional<fs::SaveDataSpaceId> space_id, fs::SaveDataId save_id) {
        if (space_id.has_value()) {
            std::shared_ptr<fs::fsa::IFileSystem> fs;
            R_TRY(OpenSpaceFileSystem(std::addressof(fs), *space_id));
            R_RETURN(ReadExtraData(out, fs.get(), save_id));
        }

        for (const auto candidate : SearchOrder) {
            std::shared_ptr<fs::fsa::IFileSystem> fs;
            if (OpenSpaceFileSystem(std::addressof(fs), candidate).IsFailure()) {
                continue;
            }
            if (R_SUCCEEDED(ReadExtraData(out, fs.get(), save_id))) {
                R_SUCCEED();
            }
        }
        R_THROW(fs::ResultTargetNotFound());
    }

    Result WriteSaveDataExtraData(fs::SaveDataSpaceId space_id, fs::SaveDataId save_id, const fs::SaveDataExtraData &extra_data) {
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(OpenSpaceFileSystem(std::addressof(fs), space_id));
        R_RETURN(WriteExtraData(fs.get(), save_id, extra_data));
    }


    namespace {

        bool FilterIncludes(const fs::SaveDataFilter &filter, const fs::SaveDataAttribute &attr) {
            if (filter.use_program_id     && attr.program_id          != filter.attribute.program_id)          { return false; }
            if (filter.use_save_data_type && attr.type                != filter.attribute.type)                { return false; }
            if (filter.use_user_id        && attr.user_id             != filter.attribute.user_id)             { return false; }
            if (filter.use_save_data_id   && attr.system_save_data_id != filter.attribute.system_save_data_id) { return false; }
            if (filter.use_index          && attr.index               != filter.attribute.index)               { return false; }
            /* A secondary-rank search only matches secondary saves. */
            if (filter.rank == fs::SaveDataRank::Secondary && attr.rank != fs::SaveDataRank::Secondary)        { return false; }
            return true;
        }

    }

    Result ExtendSaveData(fs::SaveDataSpaceId space_id, fs::SaveDataId save_id, s64 available_size, s64 journal_size) {
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(OpenSpaceFileSystem(std::addressof(fs), space_id));

        fs::SaveDataExtraData extra;
        R_TRY(ReadExtraData(std::addressof(extra), fs.get(), save_id));
        R_UNLESS(available_size >= extra.available_size && journal_size >= extra.journal_size, fs::ResultInvalidArgument());

        extra.available_size = available_size;
        extra.journal_size   = journal_size;
        R_RETURN(WriteExtraData(fs.get(), save_id, extra));
    }

    Result GetFreeSpaceSizeForSaveData(s64 *out, fs::SaveDataSpaceId space_id) {
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        switch (space_id) {
            case fs::SaveDataSpaceId::SdSystem:
            case fs::SaveDataSpaceId::SdUser:
                {
                    auto *source = GetContentSource();
                    R_UNLESS(source != nullptr, fs::ResultSdCardAccessFailed());
                    R_TRY(source->OpenSdCardFileSystem(std::addressof(fs)));
                }
                break;
            case fs::SaveDataSpaceId::Temporary:
                /* Temporary storage is on the User partition: a console reports the same space for both. */
                R_TRY(OpenSpaceFileSystem(std::addressof(fs), fs::SaveDataSpaceId::User));
                break;
            default:
                R_TRY(OpenSpaceFileSystem(std::addressof(fs), space_id));
                break;
        }

        fs::Path root;
        R_TRY(MakePath(std::addressof(root), "/"));
        R_RETURN(fs->GetFreeSpaceSize(out, root));
    }

    Result FindSaveData(s64 *out_count, fs::SaveDataInfo *out, size_t max_count, fs::SaveDataSpaceId space_id, const fs::SaveDataFilter &filter, s64 skip) {
        *out_count = 0;

        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(OpenSpaceFileSystem(std::addressof(fs), space_id));

        fs::Path dir_path;
        R_TRY(MakePath(std::addressof(dir_path), "/save"));

        std::unique_ptr<fs::fsa::IDirectory> dir;
        R_TRY_CATCH(fs->OpenDirectory(std::addressof(dir), dir_path, fs::OpenDirectoryMode_Directory)) {
            /* No saves were ever created in this space. */
            R_CATCH(fs::ResultPathNotFound) { R_SUCCEED(); }
        } R_END_TRY_CATCH;

        s64 found = 0;
        while (static_cast<size_t>(found) < max_count) {
            fs::DirectoryEntry entry;
            s64 read = 0;
            R_TRY(dir->Read(std::addressof(read), std::addressof(entry), 1));
            if (read == 0) {
                break;
            }

            char *end = nullptr;
            const fs::SaveDataId save_id = std::strtoull(entry.name, std::addressof(end), 16);
            if (end == entry.name || *end != '\x00') {
                continue;
            }

            fs::SaveDataExtraData extra;
            if (R_FAILED(ReadExtraData(std::addressof(extra), fs.get(), save_id)) || !FilterIncludes(filter, extra.attr)) {
                continue;
            }
            if (skip > 0) {
                --skip;
                continue;
            }

            auto &info = out[found++];
            std::memset(std::addressof(info), 0, sizeof(info));
            info.save_data_id        = save_id;
            info.space_id            = space_id;
            info.type                = extra.attr.type;
            info.user_id             = extra.attr.user_id;
            info.system_save_data_id = extra.attr.system_save_data_id;
            info.program_id          = extra.attr.program_id;
            info.size                = extra.available_size + extra.journal_size;
            info.index               = extra.attr.index;
            info.rank                = extra.attr.rank;
        }

        *out_count = found;
        R_SUCCEED();
    }

    Result SaveDataInfoReader::Read(ams::sf::Out<s64> out_count, const ams::sf::OutBuffer &out_entries) {
        const size_t max_count = out_entries.GetSize() / sizeof(fs::SaveDataInfo);
        s64 count = 0;
        R_TRY(FindSaveData(std::addressof(count), reinterpret_cast<fs::SaveDataInfo *>(out_entries.GetPointer()), max_count, m_space_id, m_filter, m_read));
        m_read += count;
        *out_count = count;
        R_SUCCEED();
    }

}
