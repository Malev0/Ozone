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
#include "fs_host_file_system.hpp"
#include "fs_semihosting.hpp"
#include "fs_nand.hpp"

/* FS for the Switch 2 research emulator, stage A.                                               */
/*                                                                                               */
/* The service layer is libstratosphere's fssrv (Atmosphère's FS reimplementation, structured   */
/* after Nintendo's FS): fsp-srv, fsp-pr and fsp-ldr with Nintendo's session counts. Content     */
/* comes from the host through semihosting instead of from NCAs on NAND partitions.             */

namespace ams {

    namespace fs::emu {

        namespace {

            alignas(os::MemoryPageSize) constinit char g_buffer_pool[1_MB];
            constexpr size_t HeapSize = 24_MB; /* Mods are laid over a game in here. */
            alignas(os::MemoryPageSize) constinit u8 g_heap_memory[HeapSize];
            constinit lmem::HeapHandle g_heap_handle = nullptr;

        }

        void InitializeHeap() {
            g_heap_handle = lmem::CreateExpHeap(g_heap_memory, sizeof(g_heap_memory), lmem::CreateOption_ThreadSafe);
        }

        void *Allocate(size_t size) {
            return lmem::AllocateFromExpHeap(g_heap_handle, size);
        }

        void Deallocate(void *p, size_t size) {
            AMS_UNUSED(size);
            lmem::FreeToExpHeap(g_heap_handle, p);
        }

        namespace {

            /* Host-side configuration: ounce-hostfs.cfg in QEMU's working directory. */
            /*   line 1: system content root, holding <program id>/exefs/...        */
            /*   line 2: SD card root                                               */
            /*   line 3: NAND image (ounce/tools/mknand), optional                  */
            /*   line 4: the key file, read by spl                                  */
            /*   line 5: [NOT STOCK] game card image (.xci), optional               */
            constexpr const char ConfigPath[] = "ounce-hostfs.cfg";

            /* [NOT STOCK] A boot partition whose contents we do not have: the console's size, and zeroes. */
            class EmptyPartitionFile final : public fs::fsa::IFile, public fs::impl::Newable {
                public:
                    static constexpr s64 Size = 32_MB;
                private:
                    virtual Result DoRead(size_t *out, s64 offset, void *buffer, size_t size, const fs::ReadOption &option) override {
                        size_t read_size = 0;
                        R_TRY(this->DryRead(std::addressof(read_size), offset, size, option, fs::OpenMode_Read));
                        std::memset(buffer, 0, read_size);
                        *out = read_size;
                        R_SUCCEED();
                    }

                    virtual Result DoGetSize(s64 *out) override { *out = Size; R_SUCCEED(); }
                    virtual Result DoFlush() override { R_SUCCEED(); }

                    virtual Result DoWrite(s64 offset, const void *buffer, size_t size, const fs::WriteOption &option) override {
                        AMS_UNUSED(offset, buffer, size, option);
                        R_THROW(fs::ResultUnsupportedOperation());
                    }

                    virtual Result DoSetSize(s64 size) override {
                        AMS_UNUSED(size);
                        R_THROW(fs::ResultUnsupportedOperation());
                    }

                    virtual Result DoOperateRange(void *dst, size_t dst_size, fs::OperationId op_id, s64 offset, s64 size, const void *src, size_t src_size) override {
                        AMS_UNUSED(dst, dst_size, op_id, offset, size, src, src_size);
                        R_THROW(fs::ResultUnsupportedOperation());
                    }

                    virtual sf::cmif::DomainObjectId GetDomainObjectId() const override { return sf::cmif::InvalidDomainObjectId; }
            };

            constinit char g_system_root[fs::EntryNameLengthMax + 1] = {};
            constinit char g_sd_card_root[fs::EntryNameLengthMax + 1] = {};
            constinit char g_nand_image[fs::EntryNameLengthMax + 1] = {};
            constinit char g_game_card_image[fs::EntryNameLengthMax + 1] = {};

            void ReadLine(char *dst, size_t dst_size, const char *&src, const char *end) {
                size_t len = 0;
                while (src < end && *src != '\n' && *src != '\r') {
                    if (len + 1 < dst_size) {
                        dst[len++] = *src;
                    }
                    ++src;
                }
                dst[len] = 0;
                while (src < end && (*src == '\n' || *src == '\r')) {
                    ++src;
                }
            }

            void LoadConfig() {
                const s64 handle = semihosting::Open(ConfigPath, semihosting::OpenMode_ReadBinary);
                AMS_ABORT_UNLESS(handle >= 0);
                ON_SCOPE_EXIT { semihosting::Close(handle); };

                char buf[0x1000] = {};
                const s64 size = std::min<s64>(semihosting::GetLength(handle), sizeof(buf) - 1);
                AMS_ABORT_UNLESS(size > 0);
                AMS_ABORT_UNLESS(semihosting::Read(handle, buf, size) == 0);

                const char *cur = buf;
                ReadLine(g_system_root, sizeof(g_system_root), cur, buf + size);
                ReadLine(g_sd_card_root, sizeof(g_sd_card_root), cur, buf + size);
                ReadLine(g_nand_image, sizeof(g_nand_image), cur, buf + size);

                /* [NOT STOCK] The card slot's host file, after the key file's line. */
                char key_file[fs::EntryNameLengthMax + 1];
                ReadLine(key_file, sizeof(key_file), cur, buf + size);
                ReadLine(g_game_card_image, sizeof(g_game_card_image), cur, buf + size);

                Log("[fs] host system content: %s\n", g_system_root);
                Log("[fs] host SD card: %s\n", g_sd_card_root);
                if (g_game_card_image[0] != 0) {
                    Log("[fs] host game card image: %s\n", g_game_card_image);
                }
            }

            class HostContentSource final : public fssrv::emu::IContentSource {
                public:
                    virtual Result OpenCodeFileSystem(std::shared_ptr<fs::fsa::IFileSystem> *out, ncm::ProgramId program_id, ncm::StorageId storage_id) override {
                        char root[fs::EntryNameLengthMax + 1];
                        util::TSNPrintf(root, sizeof(root), "%s/%016lx/exefs", g_system_root, program_id.value);
                        Log("[fs] OpenCodeFileSystem(%016lx, storage %u) -> %s\n", program_id.value, static_cast<u32>(storage_id), root);

                        /* Check that the program exists before handing out a file system for it. */
                        {
                            char npdm[fs::EntryNameLengthMax + 1];
                            util::TSNPrintf(npdm, sizeof(npdm), "%s/main.npdm", root);
                            const s64 handle = semihosting::Open(npdm, semihosting::OpenMode_ReadBinary);
                            R_UNLESS(handle >= 0, fs::ResultTargetNotFound());
                            semihosting::Close(handle);
                        }

                        auto fs = fssystem::AllocateShared<HostFileSystem>(root);
                        R_UNLESS(fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                        *out = std::move(fs);
                        R_SUCCEED();
                    }

                    virtual Result OpenDataFile(std::unique_ptr<fs::fsa::IFile> *out, ncm::DataId id, ncm::StorageId storage_id) override {
                        Log("[fs] OpenDataStorageByDataId(%016lx, storage %u)\n", id.value, static_cast<u32>(storage_id));
                        R_UNLESS(storage_id == ncm::StorageId::BuiltInSystem, fs::ResultTargetNotFound());
                        char name[32];
                        util::TSNPrintf(name, sizeof(name), "/%016lx.romfs", id.value);
                        fs::Path path;
                        R_TRY(path.InitializeWithNormalization(name));

                        /* [NOT STOCK] An image in romfs-override replaces the firmware's own. Used to edit the  */
                        /* list of games that must be updated before they start (0400000000000828).             */
                        HostFileSystem overrides("romfs-override");
                        if (R_SUCCEEDED(overrides.OpenFile(out, path, fs::OpenMode_Read))) {
                            Log("[fs] %016lx: using romfs-override\n", id.value);
                            R_SUCCEED();
                        }

                        HostFileSystem images("romfs");
                        R_TRY_CATCH(images.OpenFile(out, path, fs::OpenMode_Read)) {
                            R_CONVERT(fs::ResultPathNotFound, fs::ResultTargetNotFound())
                        } R_END_TRY_CATCH;
                        R_SUCCEED();
                    }

                    virtual Result OpenBisPartitionFile(std::unique_ptr<fs::fsa::IFile> *out, fs::BisPartitionId id) override {
                        /* Raw partitions are image files in the dtb directory of QEMU's working dir,  */
                        /* copied from the console's NAND dump. They are console-specific: keep them    */
                        /* local. CalibrationBinary (PRODINFO) is read by settings for set:cal.         */
                        const char *name = nullptr;
                        switch (id) {
                            case fs::BisPartitionId::DeviceTreeBlob:    name = "/DeviceTreeBlob.bin"; break;
                            case fs::BisPartitionId::CalibrationBinary: name = "/CalibrationBinary.bin"; break;
                            case fs::BisPartitionId::BootPartition1Root: name = "/BootPartition1Root.bin"; break;
                            case fs::BisPartitionId::BootPartition2Root: name = "/BootPartition2Root.bin"; break;
                            case fs::BisPartitionId::UserDataRoot:
                                /* The whole user area, so its size is our image's (the console's is 255550554112). */
                                R_RETURN(OpenNandImageFile(out));
                            case fs::BisPartitionId::User:
                            case fs::BisPartitionId::System:
                            case fs::BisPartitionId::SystemProperPartition:
                                /* FS itself has these mounted, and stock refuses a raw storage over them. */
                                R_THROW(fs::ResultTargetLocked());
                            case fs::BisPartitionId::BootConfigAndPackage2Part1:
                            case fs::BisPartitionId::BootConfigAndPackage2Part2:
                            case fs::BisPartitionId::BootConfigAndPackage2Part3:
                            case fs::BisPartitionId::BootConfigAndPackage2Part4:
                            case fs::BisPartitionId::BootConfigAndPackage2Part5:
                            case fs::BisPartitionId::BootConfigAndPackage2Part6:
                            case fs::BisPartitionId::SafeMode:
                            case fs::BisPartitionId::SystemProperEncryption:
                                /* Not raw storage ids on Switch 2. */
                                R_THROW(fs::ResultInvalidArgument());
                            default:
                                Log("[fs] OpenBisStorage(%u): raw partition not available\n", static_cast<u32>(id));
                                R_THROW(fs::ResultPartitionNotFound());
                        }
                        HostFileSystem images("dtb");
                        fs::Path path;
                        R_TRY(path.InitializeWithNormalization(name));
                        R_TRY_CATCH(images.OpenFile(out, path, fs::OpenMode_Read)) {
                            R_CATCH(fs::ResultPathNotFound) {
                                R_UNLESS(id == fs::BisPartitionId::BootPartition1Root || id == fs::BisPartitionId::BootPartition2Root, fs::ResultPartitionNotFound());
                                auto file = std::make_unique<EmptyPartitionFile>();
                                R_UNLESS(file != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                                *out = std::move(file);
                                R_SUCCEED();
                            }
                        } R_END_TRY_CATCH;
                        Log("[fs] OpenBisStorage(%u) -> dtb%s\n", static_cast<u32>(id), name);
                        R_SUCCEED();
                    }

                    virtual Result OpenSdCardFileSystem(std::shared_ptr<fs::fsa::IFileSystem> *out) override {
                        R_UNLESS(g_sd_card_root[0] != 0, fs::ResultSdCardAccessFailed());
                        auto fs = fssystem::AllocateShared<HostFileSystem>(g_sd_card_root, true);
                        R_UNLESS(fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                        *out = std::move(fs);
                        R_SUCCEED();
                    }

                    virtual Result OpenBisFileSystem(std::shared_ptr<fs::fsa::IFileSystem> *out, fs::BisPartitionId id) override {
                        R_RETURN(fs::emu::OpenBisFileSystem(out, id));
                    }

                    /* [NOT STOCK] While "<image>.eject" exists the slot is empty. */
                    virtual bool IsGameCardEjectRequested() override {
                        char marker[fs::EntryNameLengthMax + 8];
                        util::TSNPrintf(marker, sizeof(marker), "%s.eject", g_game_card_image);
                        const s64 handle = semihosting::Open(marker, semihosting::OpenMode_ReadBinary);
                        if (handle < 0) {
                            return false;
                        }
                        semihosting::Close(handle);
                        return true;
                    }

                    /* [NOT STOCK] The card is the host file, opened for reading only. */
                    virtual Result OpenGameCardImage(std::unique_ptr<fs::fsa::IFile> *out) override {
                        R_RETURN(OpenHostFile(out, g_game_card_image));
                    }
            };

            constinit util::TypedStorage<HostContentSource> g_content_source = {};

            /* [NOT STOCK] Watches the host for the card being inserted or ejected. A console's card */
            /* slot raises an interrupt.                                                             */
            constexpr TimeSpan GameCardPollInterval = TimeSpan::FromSeconds(1);

            os::ThreadType g_game_card_thread;
            alignas(os::ThreadStackAlignment) constinit u8 g_game_card_thread_stack[16_KB];

            void GameCardThreadFunction(void *) {
                while (true) {
                    os::SleepThread(GameCardPollInterval);
                    fssrv::emu::UpdateGameCardSlot();
                }
            }

            /* [NOT STOCK] Without a slot in the configuration, nothing is done. A card whose image is */
            /* there at boot is in from the start.                                                    */
            void InitializeGameCardSlot() {
                if (g_game_card_image[0] == 0) {
                    return;
                }
                fssrv::emu::UpdateGameCardSlot();
                R_ABORT_UNLESS(os::CreateThread(std::addressof(g_game_card_thread), GameCardThreadFunction, nullptr, g_game_card_thread_stack, sizeof(g_game_card_thread_stack), os::GetThreadPriority(os::GetCurrentThread())));
                os::StartThread(std::addressof(g_game_card_thread));
            }

            /* Program registry (fsp-pr). */
            constinit util::TypedStorage<fssrv::ProgramRegistryServiceImpl> g_program_registry_service = {};

        }

        void FsMain() {
            Log("[fs] research emulator FS (stage A: host content) starting\n");

            /* Allocators. */
            fs::SetAllocator(Allocate, Deallocate);
            fssystem::InitializeAllocator(Allocate, Deallocate);
            fssystem::InitializeAllocatorForSystem(Allocate, Deallocate);
            R_ABORT_UNLESS(fssystem::InitializeBufferPool(g_buffer_pool, sizeof(g_buffer_pool)));
            fs::SetEnabledAutoAbort(false);

            /* Content. */
            LoadConfig();
            InitializeNand(g_nand_image);
            util::ConstructAt(g_content_source);
            fssrv::emu::SetContentSource(util::GetPointer(g_content_source));
            InitializeGameCardSlot();

            /* Program registry. */
            util::ConstructAt(g_program_registry_service, fssrv::ProgramRegistryServiceImpl::Configuration{});
            fssrv::ProgramRegistryImpl::Initialize(util::GetPointer(g_program_registry_service));

            /* fsp-srv, fsp-pr, fsp-ldr. */
            fssrv::InitializeFileSystemProxyServer(1);
            Log("[fs] fsp-srv, fsp-pr and fsp-ldr registered\n");

            fssrv::LoopFileSystemProxyServer();
        }

    }

    namespace init {

        void InitializeSystemModule() {
            fs::emu::InitializeHeap();
            R_ABORT_UNLESS(sm::Initialize());
        }

        void FinalizeSystemModule() { /* ... */ }

        void Startup() { /* ... */ }

    }

    void NORETURN Exit(int rc) {
        AMS_UNUSED(rc);
        AMS_ABORT("Exit called by immortal process");
    }

    void Main() {
        fs::emu::FsMain();
        AMS_ABORT("FS server loop exited");
    }

}

void *operator new(size_t size) {
    return ams::fs::emu::Allocate(size);
}

void *operator new(size_t size, const std::nothrow_t &) {
    return ams::fs::emu::Allocate(size);
}

void operator delete(void *p) {
    return ams::fs::emu::Deallocate(p, 0);
}

void operator delete(void *p, size_t size) {
    return ams::fs::emu::Deallocate(p, size);
}

void *operator new[](size_t size) {
    return ams::fs::emu::Allocate(size);
}

void *operator new[](size_t size, const std::nothrow_t &) {
    return ams::fs::emu::Allocate(size);
}

void operator delete[](void *p) {
    return ams::fs::emu::Deallocate(p, 0);
}

void operator delete[](void *p, size_t size) {
    return ams::fs::emu::Deallocate(p, size);
}
