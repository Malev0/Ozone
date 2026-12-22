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
#include <stratosphere/fssrv/fssrv_interface_adapters.hpp>
#include "impl/fssrv_allocator_for_service_framework.hpp"
#include "impl/fssrv_program_info.hpp"
#include <stratosphere/fssrv/fssrv_emulator_content_source.hpp>
#include "fssrv_emulator_save_data.hpp"
#include "fssrv_emulator_device_operator.hpp"
#include "fssrv_emulator_error_context.hpp"
#include "fssrv_emulator_event_notifier.hpp"
#include "fssrv_emulator_game_card.hpp"
#include "fssrv_emulator_nca_service.hpp"
#include "fssrv_emulator_layered_fs.hpp"

namespace ams::fssrv {

    FileSystemProxyImpl::FileSystemProxyImpl() {
        /* TODO: Set core impl. */
        m_process_id = os::InvalidProcessId.value;
    }

    FileSystemProxyImpl::~FileSystemProxyImpl() {
        /* ... */
    }

    namespace {

        /* TODO FS-REIMPL: each caller is a command not reimplemented yet. Log it, and fail the request */
        /* the way an unsupported operation fails, instead of aborting FS.                             */
        /* The time the time service last gave FS (commands 600 and 611), with the tick it was set at, */
        /* so FS can stamp file times between updates. */
        constinit os::SdkMutex g_posix_time_mutex;
        constinit s64 g_posix_time_base       = 0;
        constinit s64 g_posix_time_base_tick  = 0;
        constinit s32 g_posix_time_difference = 0;
        constinit bool g_posix_time_is_set    = false;

        constinit bool g_error_context_service_ready = false;

        void SetPosixTimeBase(s64 posix_time, s32 time_difference) {
            std::scoped_lock lk(g_posix_time_mutex);
            g_posix_time_base       = posix_time;
            g_posix_time_base_tick  = os::GetSystemTick().GetInt64Value();
            g_posix_time_difference = time_difference;
            g_posix_time_is_set     = true;
        }

        constinit bool g_sd_card_accessible = false;

        Result NotImplementedForEmulator(const char *name) {
            char buf[0x80];
            const int len = util::TSNPrintf(buf, sizeof(buf), "[fs] %s is not implemented\n", name);
            static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
            R_THROW(fs::ResultNotImplemented());
        }

    }

    namespace {

        Result WrapFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> &out, std::shared_ptr<fs::fsa::IFileSystem> &&fs) {
            auto sf_fs = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IFileSystem, impl::FileSystemInterfaceAdapter>(std::move(fs), fs::PathFlags{}, false);
            R_UNLESS(sf_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
            *out = std::move(sf_fs);
            R_SUCCEED();
        }

    }


    namespace {

        /* Programs of the BuiltInSystem storage are the firmware's host directories; everything installed */
        /* (BuiltInUser, SdCard) is NCAs resolved through lr.                                              */
        Result GetCallerProgram(ncm::ProgramId *out_id, ncm::StorageId *out_storage, u64 process_id);

        /* The programs of multi-program applications, as ns registers them. */
        class ProgramIndexMap {
            private:
                static constexpr s32 MaxCount = 0x100;
            private:
                os::SdkMutex m_mutex;
                fs::ProgramIndexMapInfo m_infos[MaxCount];
                s32 m_count;
            private:
                const fs::ProgramIndexMapInfo *Find(ncm::ProgramId program_id) const {
                    for (s32 i = 0; i < m_count; ++i) {
                        if (m_infos[i].program_id == program_id) {
                            return m_infos + i;
                        }
                    }
                    return nullptr;
                }
            public:
                constexpr ProgramIndexMap() : m_mutex(), m_infos{}, m_count(0) { /* ... */ }

                Result Reset(const void *infos, size_t size, s32 count) {
                    R_UNLESS(0 <= count && count <= MaxCount,                    fs::ResultInvalidArgument());
                    R_UNLESS(size >= count * sizeof(fs::ProgramIndexMapInfo),    fs::ResultInvalidArgument());

                    std::scoped_lock lk(m_mutex);
                    std::memcpy(m_infos, infos, count * sizeof(fs::ProgramIndexMapInfo));
                    m_count = count;
                    R_SUCCEED();
                }

                Result GetProgram(ncm::ProgramId *out, ncm::ProgramId program_id, u8 index) {
                    std::scoped_lock lk(m_mutex);

                    const auto *own = this->Find(program_id);
                    if (own == nullptr) {
                        R_UNLESS(index == 0, fs::ResultTargetNotFound());
                        *out = program_id;
                        R_SUCCEED();
                    }

                    for (s32 i = 0; i < m_count; ++i) {
                        if (m_infos[i].base_program_id == own->base_program_id && m_infos[i].program_index == index) {
                            *out = m_infos[i].program_id;
                            R_SUCCEED();
                        }
                    }
                    R_THROW(fs::ResultTargetNotFound());
                }

                void GetIndex(u32 *out_index, u32 *out_count, ncm::ProgramId program_id) {
                    std::scoped_lock lk(m_mutex);

                    /* A program outside a multi-program application is index 0 of 1. */
                    *out_index = 0;
                    *out_count = 1;
                    if (const auto *own = this->Find(program_id); own != nullptr) {
                        *out_index = own->program_index;
                        *out_count = std::count_if(m_infos, m_infos + m_count, [&](const auto &info) { return info.base_program_id == own->base_program_id; });
                    }
                }
        };

        constinit ProgramIndexMap g_program_index_map;

        bool IsHostBackedStorage(ncm::StorageId storage_id) {
            return storage_id == ncm::StorageId::BuiltInSystem;
        }

        /* A program's data as the program sees it: with the SD card's mods, which are for the first */
        /* program of an application.                                                                */
        Result OpenLayeredDataStorageOfProgram(std::shared_ptr<fs::IStorage> *out, ncm::ProgramId program_id, ncm::StorageId storage_id) {
            /* A program that is on no storage has no data. */
            R_UNLESS(storage_id != ncm::StorageId::None, fs::ResultTargetNotFound());

            R_TRY(emu::OpenDataStorageOfProgram(out, program_id, storage_id, true));
            u32 index, count;
            g_program_index_map.GetIndex(std::addressof(index), std::addressof(count), program_id);
            if (index == 0) {
                emu::ApplyDataMods(out, program_id);
            }
            R_SUCCEED();
        }

        constexpr const ncm::StorageId TitleStorages[] = { ncm::StorageId::BuiltInUser, ncm::StorageId::SdCard, ncm::StorageId::GameCard };

        /* The same for a program named only by its ID: it is where the title is installed, or on the card. */
        Result OpenLayeredDataStorageOfProgram(std::shared_ptr<fs::IStorage> *out, ncm::ProgramId program_id) {
            Result result = fs::ResultTargetNotFound();
            for (const auto storage_id : TitleStorages) {
                result = OpenLayeredDataStorageOfProgram(out, program_id, storage_id);
                R_SUCCEED_IF(R_SUCCEEDED(result));
            }
            R_THROW(result);
        }

        Result OpenFileSystemOfProgram(std::shared_ptr<fs::fsa::IFileSystem> *out, ncm::ProgramId program_id, u32 type) {
            Result result = fs::ResultTargetNotFound();
            for (const auto storage_id : TitleStorages) {
                result = emu::OpenFileSystemOfProgram(out, program_id, storage_id, type, true);
                R_SUCCEED_IF(R_SUCCEEDED(result));
            }
            R_THROW(result);
        }

        template<typename Interface, typename Adapter>
        Result WrapStorage(ams::sf::Out<ams::sf::SharedPointer<Interface>> &out, std::shared_ptr<fs::IStorage> &&storage) {
            auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<Interface, Adapter>(std::move(storage));
            R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
            *out = std::move(object);
            R_SUCCEED();
        }

    }

    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wunused-parameter"

    Result FileSystemProxyImpl::OpenFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, const fssrv::sf::FspPath &path, u32 type) {
        R_UNLESS(emu::IsContentPath(path.str), fs::ResultPathNotFound());
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(emu::OpenFileSystemByContentPath(std::addressof(fs), path.str, type));
        R_RETURN(WrapFileSystem(out, std::move(fs)));
    }

    Result FileSystemProxyImpl::FileSystemProxyImpl::SetCurrentProcess(const ams::sf::ClientProcessId &client_pid) {
        /* Set current process. */
        m_process_id = client_pid.GetValue().value;

        /* TODO: Allocate NcaFileSystemService. */
        /* TODO: Allocate SaveDataFileSystemService. */
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenDataFileSystemByCurrentProcess(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out) {
        ncm::ProgramId program_id;
        ncm::StorageId storage_id;
        R_TRY(GetCallerProgram(std::addressof(program_id), std::addressof(storage_id), m_process_id));
        R_UNLESS(!IsHostBackedStorage(storage_id), fs::ResultNotImplemented());

        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(emu::OpenFileSystemOfProgram(std::addressof(fs), program_id, storage_id, fs::impl::FileSystemProxyType_Rom, true));
        R_RETURN(WrapFileSystem(out, std::move(fs)));
    }

    Result FileSystemProxyImpl::OpenFileSystemWithPatch(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, ncm::ProgramId program_id, u32 type) {
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(OpenFileSystemOfProgram(std::addressof(fs), program_id, type));
        R_RETURN(WrapFileSystem(out, std::move(fs)));
    }

    Result FileSystemProxyImpl::OpenFileSystemWithIdObsolete(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, const fssrv::sf::FspPath &path, u64 program_id, u32 type) {
        R_RETURN(this->OpenFileSystemWithId(out, path, fs::ContentAttributes_None, program_id, type));
    }

    Result FileSystemProxyImpl::OpenFileSystemWithId(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, const fssrv::sf::FspPath &path, fs::ContentAttributes attr, u64 program_id, u32 type) {
        /* TODO FS-REIMPL: NSP packages and other non-content paths. Installed content (NCAs in the content storages) is opened here. */
        AMS_UNUSED(attr, program_id);
        if (!emu::IsContentPath(path.str)) {
            char buf[0x340];
            const int len = util::TSNPrintf(buf, sizeof(buf), "[fs] OpenFileSystemWithId(%s, program %016lx, type %u): only content storage paths are supported\n", path.str, program_id, type);
            static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
            R_THROW(fs::ResultPathNotFound());
        }

        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(emu::OpenFileSystemByContentPath(std::addressof(fs), path.str, type));
        R_RETURN(WrapFileSystem(out, std::move(fs)));
    }

    Result FileSystemProxyImpl::OpenDataFileSystemByProgramId(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, ncm::ProgramId program_id) {
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(OpenFileSystemOfProgram(std::addressof(fs), program_id, fs::impl::FileSystemProxyType_Rom));
        R_RETURN(WrapFileSystem(out, std::move(fs)));
    }

    Result FileSystemProxyImpl::OpenBisFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, const fssrv::sf::FspPath &path, u32 id) {
        /* TODO FS-REIMPL: access control; raw (non-FAT) partitions. */
        auto *source = emu::GetContentSource();
        R_UNLESS(source != nullptr, fs::ResultPartitionNotFound());
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(source->OpenBisFileSystem(std::addressof(fs), static_cast<fs::BisPartitionId>(id)));
        if (path.str[0] != 0 && !(path.str[0] == '/' && path.str[1] == 0)) {
            fs::Path sub_path;
            R_TRY(sub_path.InitializeWithNormalization(path.str));
            auto subdir_fs = fs::AllocateShared<fssystem::SubDirectoryFileSystem>(std::move(fs));
            R_UNLESS(subdir_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
            R_TRY(subdir_fs->Initialize(sub_path));
            fs = std::move(subdir_fs);
        }
        R_RETURN(WrapFileSystem(out, std::move(fs)));
    }

    Result FileSystemProxyImpl::OpenBisStorage(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, u32 id) {
        /* TODO FS-REIMPL: access control; FAT partitions as raw storage; writes. */
        auto *source = emu::GetContentSource();
        R_UNLESS(source != nullptr, fs::ResultPartitionNotFound());
        std::unique_ptr<fs::fsa::IFile> file;
        R_TRY(source->OpenBisPartitionFile(std::addressof(file), static_cast<fs::BisPartitionId>(id)));
        std::shared_ptr<fs::IStorage> storage = fssystem::AllocateShared<fs::FileStorage>(std::move(file));
        R_UNLESS(storage != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(std::move(storage));
        R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        *out = std::move(object);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::InvalidateBisCache() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenHostFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, const fssrv::sf::FspPath &path) {
        /* Invoke the modern API from the legacy API. */
        R_RETURN(this->OpenHostFileSystemWithOption(out, path, fs::MountHostOption::None._value));
    }

    Result FileSystemProxyImpl::OpenSdCardFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out) {
        /* TODO FS-REIMPL: access control, SD card detection. */
        auto *source = emu::GetContentSource();
        R_UNLESS(source != nullptr, fs::ResultSdCardAccessFailed());

        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(source->OpenSdCardFileSystem(std::addressof(fs)));
        R_RETURN(WrapFileSystem(out, std::move(fs)));
    }

    Result FileSystemProxyImpl::FormatSdCardFileSystem() {
        R_RETURN(NotImplementedForEmulator("FormatSdCardFileSystem"));
    }

    Result FileSystemProxyImpl::DeleteSaveDataFileSystem(u64 save_data_id) {
        R_RETURN(emu::DeleteSaveData(fs::SaveDataSpaceId::System, save_data_id));
    }

    Result FileSystemProxyImpl::CreateSaveDataFileSystem(const fs::SaveDataAttribute &attribute, const fs::SaveDataCreationInfo &creation_info, const fs::SaveDataMetaInfo &meta_info) {
        R_RETURN(emu::CreateSaveData(attribute, creation_info, meta_info));
    }

    Result FileSystemProxyImpl::CreateSaveDataFileSystemBySystemSaveDataId(const fs::SaveDataAttribute &attribute, const fs::SaveDataCreationInfo &creation_info) {
        R_RETURN(emu::CreateSaveData(attribute, creation_info));
    }

    Result FileSystemProxyImpl::CreateSaveDataFileSystemWithCreationInfo2(const fs::SaveDataCreationInfo2 &creation_info) {
        /* Command 37 [14.0.0+]: the attribute and creation parameters in one 0x200-byte struct. */
        const fs::SaveDataCreationInfo info = {
            .size         = creation_info.size,
            .journal_size = creation_info.journal_size,
            .block_size   = creation_info.block_size,
            .owner_id     = creation_info.owner_id,
            .flags        = creation_info.flags,
            .space_id     = creation_info.space_id,
            .pseudo       = creation_info.is_pseudo,
            .reserved     = {},
        };
        const fs::SaveDataMetaInfo meta_info = { .size = creation_info.meta_size, .type = creation_info.meta_type, .reserved = {} };
        R_RETURN(emu::CreateSaveData(creation_info.attribute, info, meta_info));
    }

    Result FileSystemProxyImpl::RegisterSaveDataFileSystemAtomicDeletion(const ams::sf::InBuffer &save_data_ids) {
        R_RETURN(NotImplementedForEmulator("RegisterSaveDataFileSystemAtomicDeletion"));
    }

    Result FileSystemProxyImpl::DeleteSaveDataFileSystemBySaveDataSpaceId(u8 indexer_space_id, u64 save_data_id) {
        R_RETURN(emu::DeleteSaveData(static_cast<fs::SaveDataSpaceId>(indexer_space_id), save_data_id));
    }

    Result FileSystemProxyImpl::FormatSdCardDryRun() {
        R_RETURN(NotImplementedForEmulator("FormatSdCardDryRun"));
    }

    Result FileSystemProxyImpl::IsExFatSupported(ams::sf::Out<bool> out) {
        /* The stock Switch 2 FS always reports exFAT support. */
        *out = true;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::DeleteSaveDataFileSystemBySaveDataAttribute(u8 space_id, const fs::SaveDataAttribute &attribute) {
        /* The save whose attribute matches exactly, as FS's save data indexer looks it up. */
        const fs::SaveDataFilter filter = {
            .use_program_id     = true,
            .use_save_data_type = true,
            .use_user_id        = true,
            .use_save_data_id   = true,
            .use_index          = true,
            .rank               = attribute.rank,
            .reserved_06        = {},
            .attribute          = attribute,
        };

        s64 count = 0;
        fs::SaveDataInfo info = {};
        R_TRY(emu::FindSaveData(std::addressof(count), std::addressof(info), 1, static_cast<fs::SaveDataSpaceId>(space_id), filter));
        R_UNLESS(count > 0, fs::ResultTargetNotFound());

        R_RETURN(emu::DeleteSaveData(static_cast<fs::SaveDataSpaceId>(space_id), info.save_data_id));
    }

    Result FileSystemProxyImpl::OpenGameCardStorage(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, u32 handle, u32 partition) {
        /* [STOCK] A raw area of the card (0 normal, 1 secure). [NOT STOCK] No access control. */
        std::shared_ptr<fs::IStorage> storage;
        R_TRY(emu::OpenGameCardSlotStorage(std::addressof(storage), handle, partition));
        R_RETURN((WrapStorage<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(out, std::move(storage))));
    }

    Result FileSystemProxyImpl::OpenGameCardFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u32 handle, u32 partition) {
        /* [STOCK] A partition of the card (0 update, 1 normal, 2 secure, 3 logo). [NOT STOCK] No */
        /* access control.                                                                         */
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(emu::OpenGameCardSlotFileSystem(std::addressof(fs), handle, partition));
        R_RETURN(WrapFileSystem(out, std::move(fs)));
    }

    Result FileSystemProxyImpl::ExtendSaveDataFileSystem(u8 space_id, u64 save_data_id, s64 available_size, s64 journal_size) {
        R_RETURN(emu::ExtendSaveData(static_cast<fs::SaveDataSpaceId>(space_id), save_data_id, available_size, journal_size));
    }

    namespace {

        /* [STOCK] The cache storage a program has with an index; only its own can be named.       */
        /* [NOT STOCK] FS also looks on the SD card, where this FS keeps no saves.                 */
        Result FindCacheStorage(fs::SaveDataInfo *out, u64 process_id, u16 index) {
            ncm::ProgramId program_id;
            ncm::StorageId storage_id;
            R_TRY(GetCallerProgram(std::addressof(program_id), std::addressof(storage_id), process_id));

            fs::SaveDataFilter filter = {};
            filter.use_program_id       = true;
            filter.use_save_data_type   = true;
            filter.use_index            = true;
            filter.attribute.program_id = program_id;
            filter.attribute.type       = fs::SaveDataType::Cache;
            filter.attribute.index      = index;

            s64 count = 0;
            R_TRY(emu::FindSaveData(std::addressof(count), out, 1, fs::SaveDataSpaceId::User, filter, 0));
            R_UNLESS(count > 0, fs::ResultTargetNotFound());
            R_SUCCEED();
        }

    }

    Result FileSystemProxyImpl::DeleteCacheStorage(u16 index) {
        fs::SaveDataInfo info;
        R_TRY(FindCacheStorage(std::addressof(info), m_process_id, index));
        R_RETURN(emu::DeleteSaveData(info.space_id, info.save_data_id));
    }

    Result FileSystemProxyImpl::GetCacheStorageSize(ams::sf::Out<s64> out_size, ams::sf::Out<s64> out_journal_size, u16 index) {
        fs::SaveDataInfo info;
        R_TRY(FindCacheStorage(std::addressof(info), m_process_id, index));

        fs::SaveDataExtraData extra;
        R_TRY(emu::ReadSaveDataExtraData(std::addressof(extra), info.space_id, info.save_data_id));
        *out_size         = extra.available_size;
        *out_journal_size = extra.journal_size;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::CreateSaveDataFileSystemWithHashSalt(const fs::SaveDataAttribute &attribute, const fs::SaveDataCreationInfo &creation_info, const fs::SaveDataMetaInfo &meta_info, const fs::HashSalt &salt) {
        /* Directory saves have no hashes to salt. */
        AMS_UNUSED(salt);
        R_RETURN(emu::CreateSaveData(attribute, creation_info, meta_info));
    }

    Result FileSystemProxyImpl::OpenHostFileSystemWithOption(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, const fssrv::sf::FspPath &path, u32 _option) {
        /* TODO: GetProgramInfo */
        /* TODO: GetAccessibility. */
        /* TODO: Check Accessibility CanRead/CanWrite */

        /* Convert the path. */
        fs::Path normalized_path;
        #if defined(ATMOSPHERE_OS_WINDOWS)
        R_TRY(normalized_path.Initialize(path.str));
        #else
        if (path.str[0] == '/' && path.str[1] == '/') {
            R_TRY(normalized_path.Initialize(path.str));
        } else {
            R_TRY(normalized_path.InitializeWithReplaceUnc(path.str));
        }
        #endif

        /* Normalize the path. */
        fs::PathFlags path_flags;
        path_flags.AllowWindowsPath();
        path_flags.AllowRelativePath();
        path_flags.AllowEmptyPath();
        R_TRY(normalized_path.Normalize(path_flags));

        /* Parse option. */
        const fs::MountHostOption option{ _option };

        /* TODO: FileSystemProxyCoreImpl::OpenHostFileSystem */
        /* TODO: use creator interfaces */
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        #if defined(ATMOSPHERE_OS_HORIZON)
        /* TODO FS-REIMPL: host file system over the target manager. Not available on Horizon builds yet. */
        AMS_UNUSED(option);
        R_THROW(fs::ResultNotImplemented());
        #else
        {
            fssrv::fscreator::LocalFileSystemCreator local_fs_creator(true);

            R_TRY(static_cast<fscreator::ILocalFileSystemCreator &>(local_fs_creator).Create(std::addressof(fs), normalized_path, option.HasPseudoCaseSensitiveFlag()));
        }
        #endif

        /* Determine path flags for the result fs. */
        fs::PathFlags host_path_flags;
        if (path.str[0] == 0) {
            host_path_flags.AllowWindowsPath();
        }

        /* Create an interface adapter. */
        auto sf_fs = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IFileSystem, impl::FileSystemInterfaceAdapter>(std::move(fs), host_path_flags, false);
        R_UNLESS(sf_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

        /* Set the output. */
        *out = std::move(sf_fs);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenSaveDataFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u8 space_id, const fs::SaveDataAttribute &attribute) {
        fs::SaveDataAttribute resolved;
        R_TRY(this->ResolveSaveDataAttribute(std::addressof(resolved), attribute));

        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(emu::OpenSaveData(std::addressof(fs), static_cast<fs::SaveDataSpaceId>(space_id), resolved));
        R_RETURN(WrapFileSystem(out, std::move(fs)));
    }

    Result FileSystemProxyImpl::OpenSaveDataFileSystemBySystemSaveDataId(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u8 space_id, const fs::SaveDataAttribute &attribute) {
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(emu::OpenSaveData(std::addressof(fs), static_cast<fs::SaveDataSpaceId>(space_id), attribute));
        R_RETURN(WrapFileSystem(out, std::move(fs)));
    }

    Result FileSystemProxyImpl::OpenReadOnlySaveDataFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u8 space_id, const fs::SaveDataAttribute &attribute) {
        fs::SaveDataAttribute resolved;
        R_TRY(this->ResolveSaveDataAttribute(std::addressof(resolved), attribute));

        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(emu::OpenSaveData(std::addressof(fs), static_cast<fs::SaveDataSpaceId>(space_id), resolved));

        auto read_only_fs = fs::AllocateShared<fs::ReadOnlyFileSystemShared>(std::move(fs));
        R_UNLESS(read_only_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        R_RETURN(WrapFileSystem(out, std::move(read_only_fs)));
    }

    Result FileSystemProxyImpl::ReadSaveDataFileSystemExtraDataBySaveDataSpaceId(const ams::sf::OutBuffer &buffer, u8 space_id, u64 save_data_id) {
        R_UNLESS(buffer.GetSize() == sizeof(fs::SaveDataExtraData), fs::ResultInvalidArgument());
        R_RETURN(emu::ReadSaveDataExtraData(reinterpret_cast<fs::SaveDataExtraData *>(buffer.GetPointer()), static_cast<fs::SaveDataSpaceId>(space_id), save_data_id));
    }

    namespace {

        Result OpenSaveDataInfoReaderImpl(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::ISaveDataInfoReader>> out, fs::SaveDataSpaceId space_id, const fs::SaveDataFilter &filter) {
            auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::ISaveDataInfoReader, emu::SaveDataInfoReader>(space_id, filter);
            R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
            out.SetValue(std::move(object));
            R_SUCCEED();
        }

    }

    namespace {

        /* TODO FS-REIMPL: make save data transfers honor this. None are implemented yet. */
        class SaveDataTransferProhibiter { /* ... */ };
        static_assert(fssrv::sf::IsISaveDataTransferProhibiter<SaveDataTransferProhibiter>);

    }

    Result FileSystemProxyImpl::OpenSaveDataTransferProhibiter(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::ISaveDataTransferProhibiter>> out, ncm::ApplicationId application_id) {
        AMS_UNUSED(application_id);

        auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::ISaveDataTransferProhibiter, SaveDataTransferProhibiter>();
        R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        out.SetValue(std::move(object));
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenSaveDataInfoReaderOnlyCacheStorage(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::ISaveDataInfoReader>> out) {
        /* TODO FS-REIMPL: also list the cache saves on the SD card. */
        fs::SaveDataFilter filter = {};
        filter.use_save_data_type = true;
        filter.attribute.type     = fs::SaveDataType::Cache;
        R_RETURN(OpenSaveDataInfoReaderImpl(out, fs::SaveDataSpaceId::User, filter));
    }

    /* TODO FS-REIMPL: access control (the unfiltered readers need SaveDataManagement). */
    Result FileSystemProxyImpl::OpenSaveDataInfoReader(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::ISaveDataInfoReader>> out) {
        R_RETURN(OpenSaveDataInfoReaderImpl(out, fs::SaveDataSpaceId::System, {}));
    }

    Result FileSystemProxyImpl::OpenSaveDataInfoReaderBySaveDataSpaceId(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::ISaveDataInfoReader>> out, u8 space_id) {
        R_RETURN(OpenSaveDataInfoReaderImpl(out, static_cast<fs::SaveDataSpaceId>(space_id), {}));
    }

    Result FileSystemProxyImpl::OpenSaveDataInfoReaderWithFilter(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::ISaveDataInfoReader>> out, u8 space_id, const fs::SaveDataFilter &filter) {
        R_RETURN(OpenSaveDataInfoReaderImpl(out, static_cast<fs::SaveDataSpaceId>(space_id), filter));
    }

    Result FileSystemProxyImpl::FindSaveDataWithFilter(ams::sf::Out<s64> out_count, const ams::sf::OutBuffer &buffer, u8 space_id, const fs::SaveDataFilter &filter) {
        R_UNLESS(buffer.GetSize() >= sizeof(fs::SaveDataInfo), fs::ResultInvalidArgument());
        R_RETURN(emu::FindSaveData(out_count.GetPointer(), reinterpret_cast<fs::SaveDataInfo *>(buffer.GetPointer()), buffer.GetSize() / sizeof(fs::SaveDataInfo), static_cast<fs::SaveDataSpaceId>(space_id), filter));
    }

    Result FileSystemProxyImpl::ReadSaveDataFileSystemExtraData(const ams::sf::OutBuffer &buffer, u64 save_data_id) {
        R_UNLESS(buffer.GetSize() == sizeof(fs::SaveDataExtraData), fs::ResultInvalidArgument());
        R_RETURN(emu::ReadSaveDataExtraData(reinterpret_cast<fs::SaveDataExtraData *>(buffer.GetPointer()), util::nullopt, save_data_id));
    }

    Result FileSystemProxyImpl::WriteSaveDataFileSystemExtraData(u64 save_data_id, u8 space_id, const ams::sf::InBuffer &buffer) {
        R_UNLESS(buffer.GetSize() == sizeof(fs::SaveDataExtraData), fs::ResultInvalidArgument());
        R_RETURN(emu::WriteSaveDataExtraData(static_cast<fs::SaveDataSpaceId>(space_id), save_data_id, *reinterpret_cast<const fs::SaveDataExtraData *>(buffer.GetPointer())));
    }

    Result FileSystemProxyImpl::ResolveSaveDataAttribute(fs::SaveDataAttribute *out, const fs::SaveDataAttribute &attribute) {
        *out = attribute;
        if (attribute.program_id.value == 0 && attribute.type != fs::SaveDataType::System && attribute.type != fs::SaveDataType::SystemBcat) {
            ncm::StorageId storage_id;
            R_TRY(GetCallerProgram(std::addressof(out->program_id), std::addressof(storage_id), m_process_id));
        }
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::WriteSaveDataFileSystemExtraDataWithMask(u64 save_data_id, u8 space_id, const ams::sf::InBuffer &buffer, const ams::sf::InBuffer &mask) {
        R_UNLESS(buffer.GetSize() == sizeof(fs::SaveDataExtraData), fs::ResultInvalidArgument());
        R_UNLESS(mask.GetSize()   == sizeof(fs::SaveDataExtraData), fs::ResultInvalidArgument());

        fs::SaveDataExtraData extra;
        R_TRY(emu::ReadSaveDataExtraData(std::addressof(extra), static_cast<fs::SaveDataSpaceId>(space_id), save_data_id));

        auto *dst = reinterpret_cast<u8 *>(std::addressof(extra));
        for (size_t i = 0; i < sizeof(extra); ++i) {
            dst[i] = (dst[i] & ~mask.GetPointer()[i]) | (buffer.GetPointer()[i] & mask.GetPointer()[i]);
        }
        R_RETURN(emu::WriteSaveDataExtraData(static_cast<fs::SaveDataSpaceId>(space_id), save_data_id, extra));
    }

    Result FileSystemProxyImpl::ReadSaveDataFileSystemExtraDataBySaveDataAttribute(const ams::sf::OutBuffer &buffer, u8 space_id, const fs::SaveDataAttribute &attribute) {
        fs::SaveDataAttribute resolved;
        R_TRY(this->ResolveSaveDataAttribute(std::addressof(resolved), attribute));

        fs::SaveDataId save_data_id;
        R_TRY(emu::GetSaveDataId(std::addressof(save_data_id), static_cast<fs::SaveDataSpaceId>(space_id), resolved));
        R_RETURN(this->ReadSaveDataFileSystemExtraDataBySaveDataSpaceId(buffer, space_id, save_data_id));
    }

    Result FileSystemProxyImpl::WriteSaveDataFileSystemExtraDataWithMaskBySaveDataAttribute(const fs::SaveDataAttribute &attribute, u8 space_id, const ams::sf::InBuffer &buffer, const ams::sf::InBuffer &mask) {
        fs::SaveDataAttribute resolved;
        R_TRY(this->ResolveSaveDataAttribute(std::addressof(resolved), attribute));

        fs::SaveDataId save_data_id;
        R_TRY(emu::GetSaveDataId(std::addressof(save_data_id), static_cast<fs::SaveDataSpaceId>(space_id), resolved));
        R_RETURN(this->WriteSaveDataFileSystemExtraDataWithMask(save_data_id, space_id, buffer, mask));
    }

    Result FileSystemProxyImpl::ReadSaveDataFileSystemExtraDataWithMaskBySaveDataAttribute(const ams::sf::OutBuffer &buffer, u8 space_id, const fs::SaveDataAttribute &attribute, const ams::sf::InBuffer &mask) {
        R_UNLESS(mask.GetSize() == sizeof(fs::SaveDataExtraData), fs::ResultInvalidArgument());
        R_TRY(this->ReadSaveDataFileSystemExtraDataBySaveDataAttribute(buffer, space_id, attribute));

        for (size_t i = 0; i < sizeof(fs::SaveDataExtraData); ++i) {
            buffer.GetPointer()[i] &= mask.GetPointer()[i];
        }
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenSaveDataMetaFile(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFile>> out, u8 space_id, const fs::SaveDataAttribute &attribute, u32 type) {
        fs::SaveDataAttribute resolved;
        R_TRY(this->ResolveSaveDataAttribute(std::addressof(resolved), attribute));

        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(emu::OpenSaveDataMetaDirectory(std::addressof(fs), static_cast<fs::SaveDataSpaceId>(space_id), resolved));

        auto directory = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IFileSystem, impl::FileSystemInterfaceAdapter>(std::move(fs), fs::PathFlags{}, false);
        R_UNLESS(directory != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

        fssrv::sf::Path path;
        util::TSNPrintf(path.str, sizeof(path.str), "/%08x.meta", type);
        R_TRY_CATCH(directory->OpenFile(out, path, fs::OpenMode_ReadWrite)) {
            R_CONVERT(fs::ResultPathNotFound, fs::ResultTargetNotFound())
        } R_END_TRY_CATCH;
        R_SUCCEED();
    }

    /* ... */

    Result FileSystemProxyImpl::OpenImageDirectoryFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u32 id) {
        /* The album: /Album on the User partition, or /Nintendo/Album on the SD card, created */
        /* if missing, as FS does.                                                              */
        /* TODO FS-REIMPL: access control. */
        auto *source = emu::GetContentSource();
        R_UNLESS(source != nullptr, fs::ResultPartitionNotFound());

        std::shared_ptr<fs::fsa::IFileSystem> fs;
        const char *dir;
        switch (static_cast<fs::ImageDirectoryId>(id)) {
            case fs::ImageDirectoryId::Nand:
                R_TRY(source->OpenBisFileSystem(std::addressof(fs), fs::BisPartitionId::User));
                dir = "/Album";
                break;
            case fs::ImageDirectoryId::SdCard:
                R_TRY(source->OpenSdCardFileSystem(std::addressof(fs)));
                dir = "/Nintendo/Album";
                break;
            default:
                R_THROW(fs::ResultInvalidArgument());
        }

        fs::Path dir_path;
        R_TRY(dir_path.InitializeWithNormalization(dir));
        R_TRY(fssystem::EnsureDirectory(fs.get(), dir_path));

        auto subdir_fs = fs::AllocateShared<fssystem::SubDirectoryFileSystem>(std::move(fs));
        R_UNLESS(subdir_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        R_TRY(subdir_fs->Initialize(dir_path));
        R_RETURN(WrapFileSystem(out, std::move(subdir_fs)));
    }

    /* ... */

    Result FileSystemProxyImpl::OpenContentStorageFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u32 id) {
        /* Content storage is /Contents on the System or User partition (Nintendo/Contents on the SD card), */
        /* with files of 4 GiB or more stored as directories of parts.                                      */
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(emu::OpenContentStorageRoot(std::addressof(fs), static_cast<fs::ContentStorageId>(id)));
        R_RETURN(WrapFileSystem(out, std::move(fs)));
    }

    /* ... */

    namespace {

        /* The caller's program and where it was installed, from the program registry. */
        Result GetCallerProgram(ncm::ProgramId *out_id, ncm::StorageId *out_storage, u64 process_id) {
            std::shared_ptr<impl::ProgramInfo> info;
            R_TRY(GetProgramInfoByProcessId(std::addressof(info), process_id));
            *out_id      = info->GetProgramId();
            *out_storage = info->GetStorageId();
            R_SUCCEED();
        }

        /* A program's RomFS. TODO FS-REIMPL: NcaFileSystemService::OpenDataStorage mounts the     */
        /* program NCA's data section; the content source stands in for the NCA layer.             */
        Result OpenProgramRomFs(std::shared_ptr<fs::IStorage> *out, ncm::ProgramId program_id, ncm::StorageId storage_id) {
            auto *source = emu::GetContentSource();
            R_UNLESS(source != nullptr, fs::ResultTargetNotFound());
            std::unique_ptr<fs::fsa::IFile> file;
            R_TRY(source->OpenDataFile(std::addressof(file), ncm::DataId{program_id.value}, storage_id));
            auto storage = fssystem::AllocateShared<fs::FileStorage>(std::move(file));
            R_UNLESS(storage != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
            *out = std::move(storage);
            R_SUCCEED();
        }

        template<typename Interface, typename Adapter>
        Result WrapRomFs(ams::sf::Out<ams::sf::SharedPointer<Interface>> &out, ncm::ProgramId program_id, ncm::StorageId storage_id) {
            std::shared_ptr<fs::IStorage> storage;
            R_TRY(OpenProgramRomFs(std::addressof(storage), program_id, storage_id));
            auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<Interface, Adapter>(std::move(storage));
            R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
            *out = std::move(object);
            R_SUCCEED();
        }

    }

    Result FileSystemProxyImpl::OpenDataStorageByCurrentProcess(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out) {
        ncm::ProgramId program_id;
        ncm::StorageId storage_id;
        R_TRY(GetCallerProgram(std::addressof(program_id), std::addressof(storage_id), m_process_id));
        if (!IsHostBackedStorage(storage_id)) {
            std::shared_ptr<fs::IStorage> storage;
            R_TRY(OpenLayeredDataStorageOfProgram(std::addressof(storage), program_id, storage_id));
            R_RETURN((WrapStorage<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(out, std::move(storage))));
        }
        R_RETURN((WrapRomFs<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(out, program_id, storage_id)));
    }

    Result FileSystemProxyImpl::OpenDataStorageByCurrentProcessForBatchRead(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageForBatchRead>> out) {
        ncm::ProgramId program_id;
        ncm::StorageId storage_id;
        R_TRY(GetCallerProgram(std::addressof(program_id), std::addressof(storage_id), m_process_id));
        if (!IsHostBackedStorage(storage_id)) {
            std::shared_ptr<fs::IStorage> storage;
            R_TRY(OpenLayeredDataStorageOfProgram(std::addressof(storage), program_id, storage_id));
            R_RETURN((WrapStorage<fssrv::sf::IStorageForBatchRead, impl::StorageInterfaceAdapterForBatchRead>(out, std::move(storage))));
        }
        R_RETURN((WrapRomFs<fssrv::sf::IStorageForBatchRead, impl::StorageInterfaceAdapterForBatchRead>(out, program_id, storage_id)));
    }

    Result FileSystemProxyImpl::OpenDataStorageByProgramIdForBatchRead(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageForBatchRead>> out, ncm::ProgramId program_id) {
        /* TODO FS-REIMPL: check the caller may open other programs' data. */
        /* The firmware's host directories first, then installed programs. */
        if (R_SUCCEEDED((WrapRomFs<fssrv::sf::IStorageForBatchRead, impl::StorageInterfaceAdapterForBatchRead>(out, program_id, ncm::StorageId::BuiltInSystem)))) {
            R_SUCCEED();
        }
        std::shared_ptr<fs::IStorage> storage;
        R_TRY(OpenLayeredDataStorageOfProgram(std::addressof(storage), program_id));
        R_RETURN((WrapStorage<fssrv::sf::IStorageForBatchRead, impl::StorageInterfaceAdapterForBatchRead>(out, std::move(storage))));
    }

    Result FileSystemProxyImpl::OpenDataStorageByProgramId(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, ncm::ProgramId program_id) {
        /* The firmware's host directories first, then installed programs. */
        if (R_SUCCEEDED((WrapRomFs<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(out, program_id, ncm::StorageId::BuiltInSystem)))) {
            R_SUCCEED();
        }
        std::shared_ptr<fs::IStorage> storage;
        R_TRY(OpenLayeredDataStorageOfProgram(std::addressof(storage), program_id));
        R_RETURN((WrapStorage<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(out, std::move(storage))));
    }

    Result FileSystemProxyImpl::OpenDataStorageByDataId(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, ncm::DataId data_id, u8 storage_id) {
        if (!IsHostBackedStorage(static_cast<ncm::StorageId>(storage_id))) {
            std::shared_ptr<fs::IStorage> storage;
            R_TRY(emu::OpenDataStorageOfDataId(std::addressof(storage), data_id, static_cast<ncm::StorageId>(storage_id)));
            R_RETURN((WrapStorage<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(out, std::move(storage))));
        }

        auto *source = emu::GetContentSource();
        R_UNLESS(source != nullptr, fs::ResultTargetNotFound());
        std::unique_ptr<fs::fsa::IFile> file;
        R_TRY(source->OpenDataFile(std::addressof(file), data_id, static_cast<ncm::StorageId>(storage_id)));
        std::shared_ptr<fs::IStorage> storage = fssystem::AllocateShared<fs::FileStorage>(std::move(file));
        R_UNLESS(storage != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        R_RETURN((WrapStorage<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(out, std::move(storage))));
    }

    Result FileSystemProxyImpl::OpenPatchDataStorageByCurrentProcess(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out) {
        ncm::ProgramId program_id;
        ncm::StorageId storage_id;
        R_TRY(GetCallerProgram(std::addressof(program_id), std::addressof(storage_id), m_process_id));
        R_UNLESS(!IsHostBackedStorage(storage_id), fs::ResultTargetNotFound());

        std::shared_ptr<fs::IStorage> storage;
        R_TRY(emu::OpenPatchDataStorageOfProgram(std::addressof(storage), program_id, storage_id));
        R_RETURN((WrapStorage<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(out, std::move(storage))));
    }

    Result FileSystemProxyImpl::OpenDataFileSystemWithProgramIndex(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u8 index) {
        ncm::ProgramId program_id;
        ncm::StorageId storage_id;
        R_TRY(GetCallerProgram(std::addressof(program_id), std::addressof(storage_id), m_process_id));
        R_TRY(g_program_index_map.GetProgram(std::addressof(program_id), program_id, index));

        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(emu::OpenFileSystemOfProgram(std::addressof(fs), program_id, storage_id, fs::impl::FileSystemProxyType_Rom, true));
        R_RETURN(WrapFileSystem(out, std::move(fs)));
    }

    Result FileSystemProxyImpl::OpenDataStorageWithProgramIndex(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, u8 index) {
        ncm::ProgramId program_id;
        ncm::StorageId storage_id;
        R_TRY(GetCallerProgram(std::addressof(program_id), std::addressof(storage_id), m_process_id));
        R_TRY(g_program_index_map.GetProgram(std::addressof(program_id), program_id, index));

        if (IsHostBackedStorage(storage_id)) {
            R_RETURN((WrapRomFs<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(out, program_id, storage_id)));
        }

        std::shared_ptr<fs::IStorage> storage;
        R_TRY(OpenLayeredDataStorageOfProgram(std::addressof(storage), program_id, storage_id));
        R_RETURN((WrapStorage<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(out, std::move(storage))));
    }

    Result FileSystemProxyImpl::OpenDataStorageByPathObsolete(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, const fssrv::sf::FspPath &path, u32 type) {
        R_RETURN(this->OpenDataStorageByPath(out, path, fs::ContentAttributes_None, type));
    }

    Result FileSystemProxyImpl::OpenDataStorageByPath(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, const fssrv::sf::FspPath &path, fs::ContentAttributes attr, u32 type) {
        AMS_UNUSED(attr, type);
        R_UNLESS(emu::IsContentPath(path.str), fs::ResultPathNotFound());
        std::shared_ptr<fs::IStorage> storage;
        R_TRY(emu::OpenDataStorageByContentPath(std::addressof(storage), path.str));
        R_RETURN((WrapStorage<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(out, std::move(storage))));
    }

    Result FileSystemProxyImpl::OpenDeviceOperator(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IDeviceOperator>> out) {
        auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IDeviceOperator, emu::DeviceOperator>();
        R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        out.SetValue(std::move(object));
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenSdCardDetectionEventNotifier(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out) {
        auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IEventNotifier, emu::EventNotifier>(emu::EventNotifierKind::SdCardDetection);
        R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        out.SetValue(std::move(object));
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenGameCardDetectionEventNotifier(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out) {
        auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IEventNotifier, emu::EventNotifier>(emu::EventNotifierKind::GameCardDetection);
        R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        out.SetValue(std::move(object));
        R_SUCCEED();
    }

    /* [19.0.0+]/[20.0.0+]: signalled once a device is ready again after sleep.
     * The emulated devices never sleep, so the events are always signalled. */
    Result FileSystemProxyImpl::OpenSdCardAwakenReadyEventNotifier(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out) {
        auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IEventNotifier, emu::EventNotifier>(emu::EventNotifierKind::SdCardAwakenReady);
        R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        out.SetValue(std::move(object));
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenGameCardAwakenReadyEventNotifier(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out) {
        auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IEventNotifier, emu::EventNotifier>(emu::EventNotifierKind::GameCardAwakenReady);
        R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        out.SetValue(std::move(object));
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenSystemDataUpdateEventNotifier(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out) {
        auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IEventNotifier, emu::EventNotifier>(emu::EventNotifierKind::SystemDataUpdate);
        R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        out.SetValue(std::move(object));
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::NotifySystemDataUpdateEvent() {
        emu::SignalEventNotifiers(emu::EventNotifierKind::SystemDataUpdate);
        R_SUCCEED();
    }

    /* ... */

    Result FileSystemProxyImpl::SetCurrentPosixTime(s64 posix_time) {
        /* TODO: check the caller's SetTime permission once GetProgramInfo is implemented. */
        SetPosixTimeBase(posix_time, 0);
        R_SUCCEED();
    }

    /* ... */

    Result FileSystemProxyImpl::GetRightsId(ams::sf::Out<fs::RightsId> out, ncm::ProgramId program_id, ncm::StorageId storage_id) {
        R_UNLESS(!IsHostBackedStorage(storage_id), fs::ResultTargetNotFound());
        R_RETURN(emu::GetRightsIdOfProgram(out.GetPointer(), program_id, storage_id));
    }

    Result FileSystemProxyImpl::RegisterExternalKey(const fs::RightsId &rights_id, const spl::AccessKey &access_key) {
        R_RETURN(emu::RegisterExternalKey(rights_id, access_key));
    }

    Result FileSystemProxyImpl::UnregisterAllExternalKey() {
        R_RETURN(emu::UnregisterAllExternalKeys());
    }

    Result FileSystemProxyImpl::GetProgramId(ams::sf::Out<ncm::ProgramId> out_program_id, const fssrv::sf::FspPath &path, fs::ContentAttributes attr) {
        AMS_UNUSED(attr);
        R_UNLESS(emu::IsContentPath(path.str), fs::ResultPathNotFound());
        R_RETURN(emu::GetProgramIdByContentPath(out_program_id.GetPointer(), path.str));
    }

    /* [NOT STOCK] The SD card is a host directory, there is no device to detach. */
    Result FileSystemProxyImpl::DetachSdCard() {
        R_SUCCEED();
    }

    /* [NOT STOCK] The storage is host files that are written through, there is no device to shut down. */
    Result FileSystemProxyImpl::ShutdownStorage() {
        R_SUCCEED();
    }

    /* [NOT STOCK] Stock signs the save's certificate again. Our saves are directories without one. */
    /* HOME sends 0x70 more bytes after the attribute, whose fields are not known.                  */
    Result FileSystemProxyImpl::FixSaveDataCertificate(u8 space_id, const fs::SaveDataAttribute &attribute) {
        AMS_UNUSED(space_id, attribute);
        R_SUCCEED();
    }

    /* [STOCK] The owners, other than the program itself, whose saves the program's metadata lets it use. */
    Result FileSystemProxyImpl::ListAccessibleSaveDataOwnerId(ams::sf::Out<s32> out_count, const ams::sf::OutArray<ncm::ApplicationId> &out_ids, s32 offset, s32 count, ncm::ApplicationId application_id) {
        R_UNLESS(offset >= 0, fs::ResultInvalidOffset());
        R_UNLESS(count >= 0,  fs::ResultInvalidSize());
        R_UNLESS(static_cast<size_t>(count) <= out_ids.GetSize(), fs::ResultInvalidSize());

        std::shared_ptr<impl::ProgramInfo> info;
        R_TRY(GetProgramInfoByProgramId(std::addressof(info), application_id.value));

        info->GetAccessControl()->ListSaveDataOwnedId(out_count.GetPointer(), out_ids.GetPointer(), offset, count);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::GetProcessEnvironmentSource(ams::sf::Out<u8> out, const fssrv::sf::FspPath &path, fs::ContentAttributes attr) {
        /* Command 660 of Switch 2: 0 for a Switch 1 program and 1 for a Switch 2 one, which ns compares with */
        /* the platform in its content meta. [NOT STOCK] Stock's way to tell them apart is not known. The     */
        /* program id is used here, as in our loader: 01... on Switch 1 and 04... on Switch 2.                */
        AMS_UNUSED(attr);
        R_UNLESS(emu::IsContentPath(path.str), fs::ResultPathNotFound());

        ncm::ProgramId program_id;
        R_TRY(emu::GetProgramIdByContentPath(std::addressof(program_id), path.str));
        *out = (program_id.value >> 56) == 0x04 ? 1 : 0;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::GetRightsIdByPath(ams::sf::Out<fs::RightsId> out, const fssrv::sf::FspPath &path) {
        R_UNLESS(emu::IsContentPath(path.str), fs::ResultPathNotFound());
        R_RETURN(emu::GetRightsIdByContentPath(out.GetPointer(), nullptr, path.str));
    }

    Result FileSystemProxyImpl::GetRightsIdAndKeyGenerationByPathObsolete(ams::sf::Out<fs::RightsId> out, ams::sf::Out<u8> out_key_generation, const fssrv::sf::FspPath &path) {
        R_UNLESS(emu::IsContentPath(path.str), fs::ResultPathNotFound());
        R_RETURN(emu::GetRightsIdByContentPath(out.GetPointer(), out_key_generation.GetPointer(), path.str));
    }

    Result FileSystemProxyImpl::GetRightsIdAndKeyGenerationByPath(ams::sf::Out<fs::RightsId> out, ams::sf::Out<u8> out_key_generation, const fssrv::sf::FspPath &path, fs::ContentAttributes attr) {
        AMS_UNUSED(attr);
        R_UNLESS(emu::IsContentPath(path.str), fs::ResultPathNotFound());
        R_RETURN(emu::GetRightsIdByContentPath(out.GetPointer(), out_key_generation.GetPointer(), path.str));
    }

    Result FileSystemProxyImpl::SetCurrentPosixTimeWithTimeDifference(s64 posix_time, s32 time_difference) {
        /* TODO: check the caller's SetTime permission once GetProgramInfo is implemented. */
        SetPosixTimeBase(posix_time, time_difference);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::NotifyErrorContextServiceReady() {
        /* Command 1400 [15.0.0+]: the error context service (ectx, hosted by glue) is up, so FS */
        /* registers its errors there from now on.                                              */
        /* TODO: check the caller's NotifyErrorContextServiceReady permission (GetProgramInfo).      */
        #if defined(ATMOSPHERE_BOARD_NINTENDO_OUNCE)
        emu::InitializeErrorContext();
        #endif
        g_error_context_service_ready = true;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::GetFsVariant(ams::sf::Out<u8> out) {
        /* Command 1021 [23.0.0+]. Clients read one byte. A retail Switch 2 reports 2; what the */
        /* other values mean is not known.                                                     */
        *out = 2;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::GetFreeSpaceSizeForSaveData(ams::sf::Out<s64> out, u8 space_id) {
        /* The free space of the partition that holds the save data space, from our own image. */
        s64 size = 0;
        R_TRY(emu::GetFreeSpaceSizeForSaveData(std::addressof(size), static_cast<fs::SaveDataSpaceId>(space_id)));
        *out = size;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::VerifySaveDataFileSystemBySaveDataSpaceId() {
        R_RETURN(NotImplementedForEmulator("VerifySaveDataFileSystemBySaveDataSpaceId"));
    }

    Result FileSystemProxyImpl::CorruptSaveDataFileSystemBySaveDataSpaceId() {
        R_RETURN(NotImplementedForEmulator("CorruptSaveDataFileSystemBySaveDataSpaceId"));
    }

    Result FileSystemProxyImpl::QuerySaveDataInternalStorageTotalSize() {
        R_RETURN(NotImplementedForEmulator("QuerySaveDataInternalStorageTotalSize"));
    }

    Result FileSystemProxyImpl::GetSaveDataCommitId(ams::sf::Out<s64> out, u8 space_id, u64 save_data_id) {
        fs::SaveDataExtraData extra;
        R_TRY(emu::ReadSaveDataExtraData(std::addressof(extra), static_cast<fs::SaveDataSpaceId>(space_id), save_data_id));
        *out = extra.commit_id;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::UnregisterExternalKey(const fs::RightsId &rights_id) {
        R_RETURN(emu::UnregisterExternalKey(rights_id));
    }

    Result FileSystemProxyImpl::SetSdCardEncryptionSeed(const fs::EncryptionSeed &seed) {
        /* ns sets the console's SD card seed at boot. The emulated SD card is the host folder */
        /* and is not encrypted, so the seed is accepted and not used.                        */
        AMS_UNUSED(seed);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::SetSdCardAccessibility(bool accessible) {
        /* ns enables SD card access once its checks pass. The emulated SD card is always */
        /* readable, so the flag is only kept for IsSdCardAccessible.                     */
        #if defined(AMS_BUILD_FOR_DEBUGGING)
        {
            char buf[0x40];
            const int len = util::TSNPrintf(buf, sizeof(buf), "[fs] SetSdCardAccessibility(%d)\n", accessible);
            static_cast<void>(svc::OutputDebugString(buf, len));
        }
        #endif
        g_sd_card_accessible = accessible;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::IsSdCardAccessible(ams::sf::Out<bool> out) {
        *out = g_sd_card_accessible;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::IsSignedSystemPartitionOnSdCardValid(ams::sf::Out<bool> out) {
        *out = false;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenAccessFailureDetectionEventNotifier() {
        R_RETURN(NotImplementedForEmulator("OpenAccessFailureDetectionEventNotifier"));
    }

    /* ... */

    Result FileSystemProxyImpl::GetAndClearErrorInfo(ams::sf::Out<fs::FileSystemProxyErrorInfo> out) {
        /* erpt collects FS error counters for reports. None are tracked yet. */
        *out = {};
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::RegisterProgramIndexMapInfo(const ams::sf::InBuffer &buffer, s32 count) {
        R_RETURN(g_program_index_map.Reset(buffer.GetPointer(), buffer.GetSize(), count));
    }

    Result FileSystemProxyImpl::SetBisRootForHost(u32 id, const fssrv::sf::FspPath &path) {
        R_RETURN(NotImplementedForEmulator("SetBisRootForHost"));
    }

    Result FileSystemProxyImpl::SetSaveDataSize(s64 size, s64 journal_size) {
        R_RETURN(NotImplementedForEmulator("SetSaveDataSize"));
    }

    Result FileSystemProxyImpl::SetSaveDataRootPath(const fssrv::sf::FspPath &path) {
        R_RETURN(NotImplementedForEmulator("SetSaveDataRootPath"));
    }

    Result FileSystemProxyImpl::DisableAutoSaveDataCreation() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::SetGlobalAccessLogMode(u32 mode) {
        R_RETURN(NotImplementedForEmulator("SetGlobalAccessLogMode"));
    }

    Result FileSystemProxyImpl::GetGlobalAccessLogMode(ams::sf::Out<u32> out) {
        /* Access logging is off on a retail console, and SetGlobalAccessLogMode is not implemented here. */
        *out = 0;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OutputAccessLogToSdCard(const ams::sf::InBuffer &buf) {
        /* Access logging is off, as on a retail console. */
        AMS_UNUSED(buf);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::RegisterUpdatePartition() {
        R_RETURN(NotImplementedForEmulator("RegisterUpdatePartition"));
    }

    Result FileSystemProxyImpl::OpenRegisteredUpdatePartition(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out) {
        R_RETURN(NotImplementedForEmulator("OpenRegisteredUpdatePartition"));
    }

    Result FileSystemProxyImpl::GetAndClearMemoryReportInfo(ams::sf::Out<fs::MemoryReportInfo> out) {
        /* erpt collects FS heap statistics for reports. None are tracked yet. */
        *out = {};
        R_SUCCEED();
    }

    /* ... */

    Result FileSystemProxyImpl::GetProgramIndexForAccessLog(ams::sf::Out<u32> out_idx, ams::sf::Out<u32> out_count) {
        ncm::ProgramId program_id;
        ncm::StorageId storage_id;
        R_TRY(GetCallerProgram(std::addressof(program_id), std::addressof(storage_id), m_process_id));
        g_program_index_map.GetIndex(out_idx.GetPointer(), out_count.GetPointer(), program_id);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::GetFsStackUsage(ams::sf::Out<u32> out, u32 type) {
        /* Peak stack usage of FS's own thread groups. Our threads are not Nintendo's, so these are the */
        /* values a retail console reports rather than a measurement.                                  */
        constexpr const u32 StackUsage[] = { 0x7500, 0x70B0, 0x3620, 0 };
        if (type >= util::size(StackUsage)) {
            R_RETURN(NotImplementedForEmulator("GetFsStackUsage (unknown type)"));
        }
        *out = StackUsage[type];
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::UnsetSaveDataRootPath() {
        R_RETURN(NotImplementedForEmulator("UnsetSaveDataRootPath"));
    }

    Result FileSystemProxyImpl::OutputMultiProgramTagAccessLog() {
        /* Access logging is off, as on a retail console. */
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::FlushAccessLogOnSdCard() {
        /* Access logging is off, as on a retail console. */
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OutputApplicationInfoAccessLog() {
        /* Access logging is off, as on a retail console. */
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::RegisterDebugConfiguration(u32 key, s64 value) {
        R_RETURN(NotImplementedForEmulator("RegisterDebugConfiguration"));
    }

    /* [NOT STOCK] kaiHEN's commands. See fssrv_emulator_layered_fs.hpp. */
    Result FileSystemProxyImpl::KaihenSetLayeredFsEnabled(u32 enabled) {
        R_RETURN(emu::SetLayeredFsEnabled(enabled != 0));
    }

    Result FileSystemProxyImpl::KaihenSetHomebrewLaunch(u32 flags) {
        emu::SetHomebrewLaunch(flags);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::KaihenGetHomebrewLaunch(ams::sf::Out<fssrv::sf::KaihenHomebrewLaunch> out) {
        *out = emu::GetHomebrewLaunch();
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::KaihenSetCodePackage(const fssrv::sf::FspPath &path, ncm::ProgramId program_id) {
        R_RETURN(emu::SetCodePackage(path.str, program_id));
    }

    Result FileSystemProxyImpl::KaihenPrepareMods(ams::sf::Out<fssrv::sf::KaihenModSummary> out, ncm::ProgramId program_id) {
        emu::ReleaseMods();
        *out = {};
        R_SUCCEED_IF(program_id == ncm::InvalidProgramId);

        std::shared_ptr<fs::IStorage> storage;
        const Result res = OpenLayeredDataStorageOfProgram(std::addressof(storage), program_id);
        emu::KeepMods(out.GetPointer(), std::move(storage), res);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::KaihenGetProcessHandle(ams::sf::OutCopyHandle out) {
        out.SetValue(svc::PseudoHandle::CurrentProcess, false);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::KaihenOpenLoaderRoot(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystemProxyForLoader>> out) {
        *out = impl::GetFileSystemProxyForLoaderServiceObject();
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::UnregisterDebugConfiguration(u32 key) {
        R_RETURN(NotImplementedForEmulator("UnregisterDebugConfiguration"));
    }

    Result FileSystemProxyImpl::OverrideSaveDataTransferTokenSignVerificationKey(const ams::sf::InBuffer &buf) {
        R_RETURN(NotImplementedForEmulator("OverrideSaveDataTransferTokenSignVerificationKey"));
    }

    Result FileSystemProxyImpl::CorruptSaveDataFileSystemByOffset(u8 space_id, u64 save_data_id, s64 offset) {
        R_RETURN(NotImplementedForEmulator("CorruptSaveDataFileSystemByOffset"));
    }

    /* ... */

    #pragma GCC diagnostic pop

    Result FileSystemProxyImpl::OpenCodeFileSystemDeprecated(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out_fs, const fssrv::sf::Path &path, ncm::ProgramId program_id) {
        R_RETURN(NotImplementedForEmulator("OpenCodeFileSystemDeprecated"));
        AMS_UNUSED(out_fs, path, program_id);
    }

    Result FileSystemProxyImpl::OpenCodeFileSystemDeprecated2(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out_fs, ams::sf::Out<fs::CodeVerificationData> out_verif, const fssrv::sf::Path &path, ncm::ProgramId program_id) {
        R_RETURN(NotImplementedForEmulator("OpenCodeFileSystemDeprecated2"));
        AMS_UNUSED(out_fs, out_verif, path, program_id);
    }

    Result FileSystemProxyImpl::OpenCodeFileSystemDeprecated3(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out_fs, ams::sf::Out<fs::CodeVerificationData> out_verif, const fssrv::sf::Path &path, fs::ContentAttributes attr, ncm::ProgramId program_id) {
        R_RETURN(NotImplementedForEmulator("OpenCodeFileSystemDeprecated3"));
        AMS_UNUSED(out_fs, out_verif, path, attr, program_id);
    }

    Result FileSystemProxyImpl::OpenCodeFileSystemDeprecated4(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out_fs, const ams::sf::OutBuffer &out_verif, const fssrv::sf::Path &path, fs::ContentAttributes attr, ncm::ProgramId program_id) {
        R_RETURN(NotImplementedForEmulator("OpenCodeFileSystemDeprecated4"));
        AMS_UNUSED(out_fs, out_verif, path, attr, program_id);
    }

    Result FileSystemProxyImpl::OpenCodeFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out_fs, const ams::sf::OutBuffer &out_verif, fs::ContentAttributes attr, ncm::ProgramId program_id, ncm::StorageId storage_id) {
        /* TODO FS-REIMPL: NcaFileSystemService::OpenCodeFileSystem (location resolution, NCA mount, */
        /* signature verification). The content source stands in for the NCA layer.                 */
        /* There is no NCA signature to report, so the verification data says "not verified". */
        std::memset(out_verif.GetPointer(), 0, out_verif.GetSize());

        /* Installed programs are NCAs, found through the storage's location resolver. */
        if (!IsHostBackedStorage(storage_id)) {
            std::shared_ptr<fs::fsa::IFileSystem> nca_fs;
            const Result res = emu::OpenCodeFileSystemOfProgram(std::addressof(nca_fs), program_id, storage_id);
            if (R_SUCCEEDED(res)) {
                emu::ApplyCodeMods(std::addressof(nca_fs), program_id, attr);
                R_RETURN(WrapFileSystem(out_fs, std::move(nca_fs)));
            }
            /* The loader may pass no storage (the program is wherever it is installed): try the firmware's directories. */
            R_UNLESS(storage_id == ncm::StorageId::None, res);
        }

        auto *source = emu::GetContentSource();
        R_UNLESS(source != nullptr, fs::ResultTargetNotFound());

        std::shared_ptr<fs::fsa::IFileSystem> fs;
        R_TRY(source->OpenCodeFileSystem(std::addressof(fs), program_id, storage_id));
        emu::ApplySystemCodeOverride(std::addressof(fs), program_id);
        R_RETURN(WrapFileSystem(out_fs, std::move(fs)));
    }

    Result FileSystemProxyImpl::IsArchivedProgram(ams::sf::Out<bool> out, u64 process_id) {
        /* TODO FS-REIMPL: look up the program info. No program is archived in the emulator's content. */
        AMS_UNUSED(process_id);
        *out = false;
        R_SUCCEED();
    }

}
