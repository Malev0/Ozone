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
#include <stratosphere/fssrv/impl/fssrv_external_key_manager.hpp>
#include "fssrv_emulator_nca_service.hpp"
#include "fssrv_emulator_game_card.hpp"
#include "impl/fssrv_allocator_for_service_framework.hpp"

namespace ams::fssrv::emu {

    namespace {

        void Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
        void Log(const char *fmt, ...) {
            char buf[0xC0];
            std::va_list vl;
            va_start(vl, fmt);
            const int len = util::TVSNPrintf(buf, sizeof(buf), fmt, vl);
            va_end(vl);
            static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
        }

        /* ---- Library state: the creators the NCA drivers need. ---- */
        constexpr size_t BufferPoolSize        = 1_MB + 512_KB;
        constexpr size_t BufferManagerHeapSize = 2_MB;
        constexpr size_t MaxCacheCount         = 1024;
        constexpr size_t BlockSize             = 16_KB;

        alignas(os::MemoryPageSize) constinit u8 g_buffer_pool[BufferPoolSize] = {};
        alignas(os::MemoryPageSize) constinit u8 g_buffer_manager_heap[BufferManagerHeapSize] = {};

        constinit util::TypedStorage<mem::StandardAllocator> g_buffer_allocator = {};
        constinit util::TypedStorage<fssrv::MemoryResourceFromStandardAllocator> g_allocator = {};
        constinit util::TypedStorage<fssystem::FileSystemBufferManager> g_buffer_manager = {};
        constinit util::TypedStorage<fssrv::fscreator::RomFileSystemCreator>       g_rom_fs_creator = {};
        constinit util::TypedStorage<fssrv::fscreator::PartitionFileSystemCreator> g_partition_fs_creator = {};
        constinit util::TypedStorage<fssrv::fscreator::StorageOnNcaCreator>        g_storage_on_nca_creator = {};

        enum class State {
            NotInitialized,
            Ready,
            Unavailable,
        };

        constinit State g_state = State::NotInitialized;
        constinit os::SdkMutex g_state_mutex;

        constinit impl::ExternalKeyManager g_external_keys;

        constinit bool g_lr_initialized = false;

        /* Whether keys come from the spl module (the host key file). One log line if they do not. */
        Result EnsureReady() {
            std::scoped_lock lk(g_state_mutex);
            R_SUCCEED_IF(g_state == State::Ready);
            R_UNLESS(g_state != State::Unavailable, fs::ResultNotImplemented());

            /* spl registers after fs starts. As sm holds the request until then, an early caller waits here. */
            spl::InitializeForFs();

            /* Probe the header key derivation: without keys, NCAs cannot be opened. */
            {
                const auto &cfg = *fssrv::GetDefaultNcaCryptoConfiguration(true);
                spl::AccessKey access_key;
                if (R_FAILED(spl::GenerateAesKek(std::addressof(access_key), cfg.header_encryption_key_source, sizeof(cfg.header_encryption_key_source), 0, 0))) {
                    Log("[fs] NCA keys are not available (no key file); installed content cannot be opened\n");
                    g_state = State::Unavailable;
                    R_THROW(fs::ResultNotImplemented());
                }
            }

            fssystem::SetUpKekAccessKeys(true);

            util::ConstructAt(g_buffer_allocator, g_buffer_pool, BufferPoolSize);
            util::ConstructAt(g_allocator, util::GetPointer(g_buffer_allocator));
            util::ConstructAt(g_buffer_manager);
            R_ABORT_UNLESS(util::GetReference(g_buffer_manager).Initialize(MaxCacheCount, reinterpret_cast<uintptr_t>(g_buffer_manager_heap), BufferManagerHeapSize, BlockSize));

            util::ConstructAt(g_rom_fs_creator, util::GetPointer(g_allocator));
            util::ConstructAt(g_partition_fs_creator);
            util::ConstructAt(g_storage_on_nca_creator, util::GetPointer(g_allocator), *fssystem::GetNcaCryptoConfiguration(true), *fssystem::GetNcaCompressionConfiguration(), util::GetPointer(g_buffer_manager), fs::impl::GetNcaHashGeneratorFactorySelector());

            g_state = State::Ready;
            Log("[fs] NCA support ready\n");
            R_SUCCEED();
        }

        /* ---- Content paths: "@UserContent:/...", "@SystemContent:/...", "@SdCardContent:/..." (also "://"). ---- */
        struct ContentMount {
            const char *name;
            fs::ContentStorageId id;
        };

        constexpr ContentMount ContentMounts[] = {
            { "@SystemContent", fs::ContentStorageId::System },
            { "@UserContent",   fs::ContentStorageId::User   },
            { "@SdCardContent", fs::ContentStorageId::SdCard },
        };

        bool ParseContentPath(fs::ContentStorageId *out_id, const char **out_sub_path, const char *path) {
            for (const auto &mount : ContentMounts) {
                const size_t len = std::strlen(mount.name);
                if (std::strncmp(path, mount.name, len) == 0 && path[len] == ':') {
                    const char *sub = path + len + 1;
                    while (sub[0] == '/' && sub[1] == '/') {
                        ++sub;
                    }
                    *out_id       = mount.id;
                    *out_sub_path = sub;
                    return true;
                }
            }
            return false;
        }

        /* [STOCK] Paths of a game card partition: "@Gc", U, N, S or L, and the handle as 8 hex */
        /* digits, as the fs client library names its mounts.                                   */
        bool ParseGameCardPath(u32 *out_handle, fs::GameCardPartition *out_partition, const char **out_sub_path, const char *path) {
            if (std::strncmp(path, "@Gc", 3) != 0) {
                return false;
            }

            switch (path[3]) {
                case 'U': *out_partition = fs::GameCardPartition::Update; break;
                case 'N': *out_partition = fs::GameCardPartition::Normal; break;
                case 'S': *out_partition = fs::GameCardPartition::Secure; break;
                case 'L': *out_partition = fs::GameCardPartition::Logo;   break;
                default: return false;
            }

            u32 handle = 0;
            for (size_t i = 4; i < 12; ++i) {
                const char c = path[i];
                u32 digit;
                if ('0' <= c && c <= '9') {
                    digit = c - '0';
                } else if ('a' <= c && c <= 'f') {
                    digit = c - 'a' + 10;
                } else if ('A' <= c && c <= 'F') {
                    digit = c - 'A' + 10;
                } else {
                    return false;
                }
                handle = (handle << 4) | digit;
            }
            if (path[12] != ':') {
                return false;
            }

            const char *sub = path + 13;
            while (sub[0] == '/' && sub[1] == '/') {
                ++sub;
            }
            *out_handle   = handle;
            *out_sub_path = sub;
            return true;
        }

        /* [NOT STOCK] A file of a card partition for the NCA drivers. FS has its own way to one. */
        Result OpenGameCardContentFile(std::unique_ptr<fs::fsa::IFile> *out, u32 handle, fs::GameCardPartition partition, const char *sub_path) {
            std::shared_ptr<fs::fsa::IFileSystem> root;
            R_TRY(OpenGameCardSlotFileSystemForPath(std::addressof(root), handle, static_cast<u32>(partition)));

            fs::Path fs_path;
            R_TRY(fs_path.InitializeWithNormalization(sub_path));

            /* The file refers to its file system, so it is returned in an owner of both. */
            class OwningFile final : public fs::fsa::IFile, public fs::impl::Newable {
                private:
                    std::shared_ptr<fs::fsa::IFileSystem> m_fs;
                    std::unique_ptr<fs::fsa::IFile> m_file;
                public:
                    OwningFile(std::shared_ptr<fs::fsa::IFileSystem> fs, std::unique_ptr<fs::fsa::IFile> file) : m_fs(std::move(fs)), m_file(std::move(file)) { /* ... */ }
                private:
                    virtual Result DoRead(size_t *out_size, s64 offset, void *buffer, size_t size, const fs::ReadOption &option) override {
                        R_RETURN(m_file->Read(out_size, offset, buffer, size, option));
                    }

                    virtual Result DoGetSize(s64 *out_size) override {
                        R_RETURN(m_file->GetSize(out_size));
                    }

                    virtual Result DoFlush() override {
                        R_SUCCEED();
                    }

                    virtual Result DoWrite(s64 offset, const void *buffer, size_t size, const fs::WriteOption &option) override {
                        R_RETURN(m_file->Write(offset, buffer, size, option));
                    }

                    virtual Result DoSetSize(s64 size) override {
                        R_RETURN(m_file->SetSize(size));
                    }

                    virtual Result DoOperateRange(void *dst, size_t dst_size, fs::OperationId op_id, s64 offset, s64 size, const void *src, size_t src_size) override {
                        R_RETURN(m_file->OperateRange(dst, dst_size, op_id, offset, size, src, src_size));
                    }
                public:
                    virtual ams::sf::cmif::DomainObjectId GetDomainObjectId() const override {
                        return ams::sf::cmif::InvalidDomainObjectId;
                    }
            };

            std::unique_ptr<fs::fsa::IFile> file;
            R_TRY(root->OpenFile(std::addressof(file), fs_path, fs::OpenMode_Read));

            auto owner = std::make_unique<OwningFile>(std::move(root), std::move(file));
            R_UNLESS(owner != nullptr, fs::ResultAllocationMemoryFailedInNcaFileSystemServiceImplA());
            *out = std::move(owner);
            R_SUCCEED();
        }

        Result OpenContentFile(std::unique_ptr<fs::fsa::IFile> *out, const char *path) {
            /* [STOCK] Game card paths lead into the card's partitions. */
            {
                u32 handle;
                fs::GameCardPartition partition;
                const char *sub_path;
                if (ParseGameCardPath(std::addressof(handle), std::addressof(partition), std::addressof(sub_path), path)) {
                    R_RETURN(OpenGameCardContentFile(out, handle, partition, sub_path));
                }
            }

            fs::ContentStorageId id;
            const char *sub_path;
            R_UNLESS(ParseContentPath(std::addressof(id), std::addressof(sub_path), path), fs::ResultPathNotFound());

            std::shared_ptr<fs::fsa::IFileSystem> root;
            R_TRY(OpenContentStorageRoot(std::addressof(root), id));

            fs::Path fs_path;
            R_TRY(fs_path.InitializeWithNormalization(sub_path));
            R_RETURN(root->OpenFile(out, fs_path, fs::OpenMode_Read));
        }

        Result OpenNcaReader(std::shared_ptr<fssystem::NcaReader> *out, const char *path, bool require_key) {
            R_TRY(EnsureReady());

            std::unique_ptr<fs::fsa::IFile> file;
            R_TRY(OpenContentFile(std::addressof(file), path));

            std::shared_ptr<fs::IStorage> storage = fssystem::AllocateShared<fs::FileStorage>(std::move(file));
            R_UNLESS(storage != nullptr, fs::ResultAllocationMemoryFailedInNcaFileSystemServiceImplA());

            std::shared_ptr<fssystem::NcaReader> reader;
            R_TRY(util::GetReference(g_storage_on_nca_creator).CreateNcaReader(std::addressof(reader), std::move(storage)));

            /* [STOCK] A game card's NCAs have distribution type 1 and are opened like downloaded ones. */
            /* [NOT STOCK] The type is not checked against where the NCA is.                            */

            /* Titles with rights use the key registered for their rights id (from the ticket). */
            fs::RightsId rights_id;
            reader->GetRightsId(rights_id.data, sizeof(rights_id.data));
            bool has_rights = false;
            for (const auto b : rights_id.data) {
                has_rights = has_rights || (b != 0);
            }
            if (has_rights && require_key) {
                spl::AccessKey access_key;
                R_TRY(g_external_keys.Find(std::addressof(access_key), rights_id));
                reader->SetExternalDecryptionKey(std::addressof(access_key), sizeof(access_key));
                crypto::ClearMemory(std::addressof(access_key), sizeof(access_key));
            }

            *out = std::move(reader);
            R_SUCCEED();
        }

        /* The index of the NCA section holding what a proxy type asks for. */
        s32 GetSectionIndex(u32 proxy_type, const fssystem::NcaReader &reader) {
            const bool is_program = reader.GetContentType() == fssystem::NcaHeader::ContentType::Program;
            switch (proxy_type) {
                case fs::impl::FileSystemProxyType_Code:    return 0;
                case fs::impl::FileSystemProxyType_Rom:     return 1;
                case fs::impl::FileSystemProxyType_Logo:    return is_program ? 2 : 0;
                case fs::impl::FileSystemProxyType_Control: return 0;
                case fs::impl::FileSystemProxyType_Manual:  return 0;
                case fs::impl::FileSystemProxyType_Meta:    return 0;
                case fs::impl::FileSystemProxyType_Data:    return 0;
                default:                                    return -1;
            }
        }

        Result CreateFileSystemFromStorage(std::shared_ptr<fs::fsa::IFileSystem> *out, std::shared_ptr<fs::IStorage> storage, const fssystem::NcaFsHeaderReader &header_reader) {
            switch (header_reader.GetFsType()) {
                case fssystem::NcaFsHeader::FsType::RomFs:
                    R_RETURN(util::GetReference(g_rom_fs_creator).Create(out, std::move(storage)));
                case fssystem::NcaFsHeader::FsType::PartitionFs:
                    R_RETURN(util::GetReference(g_partition_fs_creator).Create(out, std::move(storage)));
                default:
                    R_THROW(fs::ResultInvalidNcaFileSystemType());
            }
        }

        Result OpenSectionStorage(std::shared_ptr<fs::IStorage> *out, fssystem::NcaFsHeaderReader *out_header, std::shared_ptr<fssystem::NcaReader> original, std::shared_ptr<fssystem::NcaReader> current, s32 index) {
            R_UNLESS(index >= 0 && current->HasFsInfo(index), fs::ResultPartitionNotFound());

            std::shared_ptr<fssystem::IAsynchronousAccessSplitter> splitter;
            if (original != nullptr) {
                R_RETURN(util::GetReference(g_storage_on_nca_creator).CreateWithPatch(out, std::addressof(splitter), out_header, std::move(original), std::move(current), index));
            }
            R_RETURN(util::GetReference(g_storage_on_nca_creator).Create(out, std::addressof(splitter), out_header, std::move(current), index));
        }

        /* ---- Program locations (lr). ---- */
        Result OpenResolver(lr::LocationResolver *out, ncm::StorageId storage_id) {
            if (!g_lr_initialized) {
                lr::Initialize();
                g_lr_initialized = true;
            }
            R_RETURN(lr::OpenLocationResolver(out, storage_id));
        }

        Result ResolveProgramPath(char *dst, size_t dst_size, ncm::ProgramId program_id, ncm::StorageId storage_id) {
            lr::LocationResolver resolver;
            R_TRY(OpenResolver(std::addressof(resolver), storage_id));

            lr::Path path;
            R_TRY_CATCH(resolver.ResolveProgramPath(std::addressof(path), program_id)) {
                R_CONVERT(lr::ResultProgramNotFound, fs::ResultTargetNotFound())
            } R_END_TRY_CATCH;

            util::Strlcpy<char>(dst, path.str, dst_size);
            R_SUCCEED();
        }

        /* The update of an application has the application's id plus 0x800. */
        ncm::ProgramId GetPatchProgramId(ncm::ProgramId program_id) {
            return ncm::ProgramId{program_id.value | 0x800};
        }

        /* Opens the program's NCA, and the NCA of its update when there is one. */
        Result OpenProgramReaders(std::shared_ptr<fssystem::NcaReader> *out_base, std::shared_ptr<fssystem::NcaReader> *out_patch, ncm::ProgramId program_id, ncm::StorageId storage_id, bool want_patch) {
            char path[fs::EntryNameLengthMax + 1];
            R_TRY(ResolveProgramPath(path, sizeof(path), program_id, storage_id));
            R_TRY(OpenNcaReader(out_base, path, true));

            out_patch->reset();
            if (want_patch && (program_id.value & 0xFFF) == 0) {
                char patch_path[fs::EntryNameLengthMax + 1];
                if (R_SUCCEEDED(ResolveProgramPath(patch_path, sizeof(patch_path), GetPatchProgramId(program_id), storage_id))) {
                    std::shared_ptr<fssystem::NcaReader> patch;
                    if (R_SUCCEEDED(OpenNcaReader(std::addressof(patch), patch_path, true))) {
                        *out_patch = std::move(patch);
                    }
                }
            }
            R_SUCCEED();
        }

    }

    bool IsContentPath(const char *path) {
        fs::ContentStorageId id;
        const char *sub;

        /* [STOCK] Content of an inserted game card has "@Gc" paths. */
        u32 handle;
        fs::GameCardPartition partition;
        if (ParseGameCardPath(std::addressof(handle), std::addressof(partition), std::addressof(sub), path)) {
            return true;
        }

        return ParseContentPath(std::addressof(id), std::addressof(sub), path);
    }

    Result OpenContentStorageRoot(std::shared_ptr<fs::fsa::IFileSystem> *out, fs::ContentStorageId id) {
        auto *source = GetContentSource();
        R_UNLESS(source != nullptr, fs::ResultPartitionNotFound());

        std::shared_ptr<fs::fsa::IFileSystem> base;
        const char *root = "/Contents";
        switch (id) {
            case fs::ContentStorageId::System:
            case fs::ContentStorageId::System0: R_TRY(source->OpenBisFileSystem(std::addressof(base), fs::BisPartitionId::System)); break;
            case fs::ContentStorageId::User:    R_TRY(source->OpenBisFileSystem(std::addressof(base), fs::BisPartitionId::User));   break;
            case fs::ContentStorageId::SdCard:  R_TRY(source->OpenSdCardFileSystem(std::addressof(base))); root = "/Nintendo/Contents"; break;
            default: R_THROW(fs::ResultInvalidArgument());
        }

        fs::Path root_path;
        R_TRY(root_path.InitializeWithNormalization(root));
        R_TRY(fssystem::EnsureDirectory(base.get(), root_path));

        auto subdir_fs = fs::AllocateShared<fssystem::SubDirectoryFileSystem>(std::move(base));
        R_UNLESS(subdir_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        R_TRY(subdir_fs->Initialize(root_path));

        /* Files of 4 GiB or more are directories of parts. */
        auto concat_fs = fs::AllocateShared<fssystem::ConcatenationFileSystem>(std::move(subdir_fs));
        R_UNLESS(concat_fs != nullptr, fs::ResultAllocationMemoryFailedInConcatenationFileSystemA());
        *out = std::move(concat_fs);
        R_SUCCEED();
    }

    Result OpenFileSystemByContentPath(std::shared_ptr<fs::fsa::IFileSystem> *out, const char *path, u32 proxy_type) {
        std::shared_ptr<fssystem::NcaReader> reader;
        R_TRY(OpenNcaReader(std::addressof(reader), path, true));

        const s32 index = GetSectionIndex(proxy_type, *reader);

        std::shared_ptr<fs::IStorage> storage;
        fssystem::NcaFsHeaderReader header_reader;
        R_TRY(OpenSectionStorage(std::addressof(storage), std::addressof(header_reader), nullptr, std::move(reader), index));
        R_RETURN(CreateFileSystemFromStorage(out, std::move(storage), header_reader));
    }

    Result OpenDataStorageByContentPath(std::shared_ptr<fs::IStorage> *out, const char *path) {
        std::shared_ptr<fssystem::NcaReader> reader;
        R_TRY(OpenNcaReader(std::addressof(reader), path, true));

        /* Program NCAs hold the RomFS in section 1, data and similar NCAs in section 0. */
        const s32 index = (reader->GetContentType() == fssystem::NcaHeader::ContentType::Program) ? 1 : 0;
        fssystem::NcaFsHeaderReader header_reader;
        R_RETURN(OpenSectionStorage(out, std::addressof(header_reader), nullptr, std::move(reader), index));
    }

    Result OpenCodeFileSystemOfProgram(std::shared_ptr<fs::fsa::IFileSystem> *out, ncm::ProgramId program_id, ncm::StorageId storage_id) {
        R_RETURN(OpenFileSystemOfProgram(out, program_id, storage_id, fs::impl::FileSystemProxyType_Code, true));
    }

    Result OpenFileSystemOfProgram(std::shared_ptr<fs::fsa::IFileSystem> *out, ncm::ProgramId program_id, ncm::StorageId storage_id, u32 proxy_type, bool with_patch) {
        R_TRY(EnsureReady());

        std::shared_ptr<fssystem::NcaReader> base, patch;
        R_TRY(OpenProgramReaders(std::addressof(base), std::addressof(patch), program_id, storage_id, with_patch));

        const s32 index = GetSectionIndex(proxy_type, *base);

        std::shared_ptr<fs::IStorage> storage;
        fssystem::NcaFsHeaderReader header_reader;
        if (patch != nullptr) {
            R_TRY(OpenSectionStorage(std::addressof(storage), std::addressof(header_reader), std::move(base), std::move(patch), index));
        } else {
            R_TRY(OpenSectionStorage(std::addressof(storage), std::addressof(header_reader), nullptr, std::move(base), index));
        }
        R_RETURN(CreateFileSystemFromStorage(out, std::move(storage), header_reader));
    }

    Result OpenDataStorageOfProgram(std::shared_ptr<fs::IStorage> *out, ncm::ProgramId program_id, ncm::StorageId storage_id, bool with_patch) {
        R_TRY(EnsureReady());

        std::shared_ptr<fssystem::NcaReader> base, patch;
        R_TRY(OpenProgramReaders(std::addressof(base), std::addressof(patch), program_id, storage_id, with_patch));

        fssystem::NcaFsHeaderReader header_reader;
        if (patch != nullptr) {
            R_RETURN(OpenSectionStorage(out, std::addressof(header_reader), std::move(base), std::move(patch), 1));
        }
        R_RETURN(OpenSectionStorage(out, std::addressof(header_reader), nullptr, std::move(base), 1));
    }

    Result OpenPatchDataStorageOfProgram(std::shared_ptr<fs::IStorage> *out, ncm::ProgramId program_id, ncm::StorageId storage_id) {
        R_TRY(EnsureReady());

        std::shared_ptr<fssystem::NcaReader> base, patch;
        R_TRY(OpenProgramReaders(std::addressof(base), std::addressof(patch), program_id, storage_id, true));
        R_UNLESS(patch != nullptr, fs::ResultTargetNotFound());

        fssystem::NcaFsHeaderReader header_reader;
        R_RETURN(OpenSectionStorage(out, std::addressof(header_reader), std::move(base), std::move(patch), 1));
    }

    Result OpenDataStorageOfDataId(std::shared_ptr<fs::IStorage> *out, ncm::DataId data_id, ncm::StorageId storage_id) {
        lr::LocationResolver resolver;
        R_TRY(OpenResolver(std::addressof(resolver), storage_id));

        lr::Path path;
        R_TRY_CATCH(resolver.ResolveDataPath(std::addressof(path), data_id)) {
            R_CONVERT(lr::ResultDataNotFound, fs::ResultTargetNotFound())
        } R_END_TRY_CATCH;

        R_RETURN(OpenDataStorageByContentPath(out, path.str));
    }

    Result GetProgramIdByContentPath(ncm::ProgramId *out, const char *path) {
        std::shared_ptr<fssystem::NcaReader> reader;
        R_TRY(OpenNcaReader(std::addressof(reader), path, false));
        *out = ncm::ProgramId{reader->GetProgramId()};
        R_SUCCEED();
    }

    Result GetRightsIdByContentPath(fs::RightsId *out, u8 *out_key_generation, const char *path) {
        std::shared_ptr<fssystem::NcaReader> reader;
        R_TRY(OpenNcaReader(std::addressof(reader), path, false));

        reader->GetRightsId(out->data, sizeof(out->data));
        if (out_key_generation != nullptr) {
            *out_key_generation = reader->GetKeyGeneration();
        }
        R_SUCCEED();
    }

    Result GetRightsIdOfProgram(fs::RightsId *out, ncm::ProgramId program_id, ncm::StorageId storage_id) {
        char path[fs::EntryNameLengthMax + 1];
        R_TRY(ResolveProgramPath(path, sizeof(path), program_id, storage_id));
        R_RETURN(GetRightsIdByContentPath(out, nullptr, path));
    }

    Result RegisterExternalKey(const fs::RightsId &rights_id, const spl::AccessKey &access_key) {
        R_RETURN(g_external_keys.Register(rights_id, access_key));
    }

    Result UnregisterExternalKey(const fs::RightsId &rights_id) {
        R_RETURN(g_external_keys.Unregister(rights_id));
    }

    Result UnregisterAllExternalKeys() {
        R_RETURN(g_external_keys.UnregisterAll());
    }

}
