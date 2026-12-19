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
#include "dt_fdt.hpp"
#include "dt_service.hpp"

/* dt for the Switch 2 research emulator.                                                       */
/*                                                                                              */
/* Serves the console's device tree, read from the DeviceTreeBlob BIS partition through FS.     */
/* The partition holds an 0x1A8-byte "SDTB" header followed by a standard FDT; the header's     */
/* signature is not verified. The program id is provisional: the real host of "dt" is in the   */
/* boot package, which has not been dumped.                                                     */

namespace ams {

    namespace dt {

        namespace {

            constexpr size_t HeapSize = 64_KB;
            alignas(os::MemoryPageSize) constinit u8 g_heap_memory[HeapSize];
            constinit lmem::HeapHandle g_heap_handle = nullptr;

            /* The DeviceTreeBlob partition is 256 KB; the tree itself is ~38 KB. */
            constexpr size_t PartitionReadSize = 256_KB;
            alignas(8) constinit u8 g_partition[PartitionReadSize];
            constinit DeviceTree g_tree;

            constexpr sm::ServiceName ServiceName = sm::ServiceName::Encode("dt");
            constexpr size_t MaxSessions = 24; /* 12 firmware modules use dt. */

            using PortMeta = tipc::PortMeta<MaxSessions, impl::IDeviceTreeInterface, DeviceTreeService, tipc::SingletonAllocator>;
            using ServerManager = tipc::ServerManager<PortMeta>;

            constinit util::TypedStorage<ServerManager> g_server_manager = {};

        }

        void *Allocate(size_t size) {
            return lmem::AllocateFromExpHeap(g_heap_handle, size);
        }

        void Deallocate(void *p, size_t size) {
            AMS_UNUSED(size);
            lmem::FreeToExpHeap(g_heap_handle, p);
        }

        void Log(const char *fmt, ...) {
            char buf[0x100];
            std::va_list vl;
            va_start(vl, fmt);
            const int len = util::TVSNPrintf(buf, sizeof(buf), fmt, vl);
            va_end(vl);
            static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
        }

        void LoadDeviceTree() {
            std::unique_ptr<fs::IStorage> storage;
            R_ABORT_UNLESS(fs::OpenBisPartition(std::addressof(storage), fs::BisPartitionId::DeviceTreeBlob));

            s64 size = 0;
            R_ABORT_UNLESS(storage->GetSize(std::addressof(size)));
            size = std::min<s64>(size, sizeof(g_partition));
            R_ABORT_UNLESS(storage->Read(0, g_partition, size));

            /* Find the FDT after the SDTB header. */
            for (size_t off = 0; off + 0x28 <= static_cast<size_t>(size); off += 4) {
                if (g_partition[off] == 0xD0 && g_partition[off + 1] == 0x0D && g_partition[off + 2] == 0xFE && g_partition[off + 3] == 0xED) {
                    if (g_tree.Initialize(g_partition + off, size - off)) {
                        Log("[dt] device tree at partition offset 0x%zx: \"%s\"\n", off, static_cast<const char *>(g_tree.GetProperty(0, "model", nullptr)));
                        return;
                    }
                }
            }
            AMS_ABORT("dt: no device tree in the DeviceTreeBlob partition");
        }

    }

    namespace init {

        void InitializeSystemModule() {
            dt::g_heap_handle = lmem::CreateExpHeap(dt::g_heap_memory, sizeof(dt::g_heap_memory), lmem::CreateOption_ThreadSafe);
            R_ABORT_UNLESS(sm::Initialize());

            fs::InitializeForSystem();
            fs::SetAllocator(dt::Allocate, dt::Deallocate);
            fs::SetEnabledAutoAbort(false);
        }

        void FinalizeSystemModule() { /* ... */ }

        void Startup() { /* ... */ }

    }

    void NORETURN Exit(int rc) {
        AMS_UNUSED(rc);
        AMS_ABORT("Exit called by immortal process");
    }

    void Main() {
        dt::LoadDeviceTree();
        dt::SetDeviceTree(std::addressof(dt::g_tree));

        util::ConstructAt(dt::g_server_manager);
        auto &server_manager = util::GetReference(dt::g_server_manager);
        server_manager.Initialize();
        server_manager.RegisterPort(dt::ServiceName, dt::MaxSessions);
        dt::Log("[dt] registered \"dt\"\n");

        server_manager.LoopAuto();
    }

}

void *operator new(size_t size) {
    return ams::dt::Allocate(size);
}

void *operator new(size_t size, const std::nothrow_t &) {
    return ams::dt::Allocate(size);
}

void operator delete(void *p) {
    return ams::dt::Deallocate(p, 0);
}

void operator delete(void *p, size_t size) {
    return ams::dt::Deallocate(p, size);
}

void *operator new[](size_t size) {
    return ams::dt::Allocate(size);
}

void *operator new[](size_t size, const std::nothrow_t &) {
    return ams::dt::Allocate(size);
}

void operator delete[](void *p) {
    return ams::dt::Deallocate(p, 0);
}

void operator delete[](void *p, size_t size) {
    return ams::dt::Deallocate(p, size);
}
