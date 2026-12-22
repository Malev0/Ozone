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
#include <mesosphere.hpp>

namespace ams::kern::svc {

    /* =============================    Common    ============================= */

    namespace {

        Result SetHeapSize(uintptr_t *out_address, size_t size) {
            /* Validate size. */
            R_UNLESS(util::IsAligned(size, ams::svc::HeapSizeAlignment), svc::ResultInvalidSize());
            R_UNLESS(size < ams::kern::MainMemorySizeMax,                svc::ResultInvalidSize());

            /* Set the heap size. */
            KProcessAddress address = Null<KProcessAddress>;
            {
                const Result result = GetCurrentProcess().GetPageTable().SetHeapSize(std::addressof(address), size);
                #if defined(MESOSPHERE_BUILD_FOR_DEBUGGING)
                if (R_FAILED(result)) {
                    /* Research aid: heap growth failures show up in modules as os OutOfMemory (0x1003). */
                    KProcess &process = GetCurrentProcess();
                    KResourceLimit *limit = process.GetResourceLimit();
                    MESOSPHERE_LOG("SetHeapSize(%lx) for %s failed %08x: pool %u, limit phys %lx/%lx, pool free %lx\n",
                                   size, process.GetName(), result.GetValue(), static_cast<u32>(process.GetMemoryPool()),
                                   limit != nullptr ? limit->GetCurrentValue(ams::svc::LimitableResource_PhysicalMemoryMax) : 0,
                                   limit != nullptr ? limit->GetLimitValue(ams::svc::LimitableResource_PhysicalMemoryMax) : 0,
                                   Kernel::GetMemoryManager().GetFreeSize(process.GetMemoryPool()));
                }
                #endif
                R_TRY(result);
            }

            /* Set the output. */
            *out_address = GetInteger(address);
            R_SUCCEED();
        }

        Result SetUnsafeLimit(size_t limit) {
            /* Ensure the size is aligned. */
            R_UNLESS(util::IsAligned(limit, PageSize), svc::ResultInvalidSize());

            /* Ensure that the size is not bigger than we can accommodate. */
            R_UNLESS(limit <= Kernel::GetMemoryManager().GetSize(KMemoryManager::Pool_Unsafe), svc::ResultOutOfRange());

            /* Set the size. */
            R_RETURN(Kernel::GetUnsafeMemory().SetLimitSize(limit));
        }

        Result MapPhysicalMemory(uintptr_t address, size_t size) {
            /* Validate address / size. */
            const size_t min_alignment = Kernel::GetMemoryManager().GetMinimumAlignment(GetCurrentProcess().GetMemoryPool());
            R_UNLESS(util::IsAligned(address, min_alignment), svc::ResultInvalidAddress());
            R_UNLESS(util::IsAligned(size,    min_alignment), svc::ResultInvalidSize());
            R_UNLESS(size > 0,                                svc::ResultInvalidSize());
            R_UNLESS((address < address + size),              svc::ResultInvalidMemoryRegion());

            /* Verify that the process has system resource. */
            auto &process = GetCurrentProcess();
            R_UNLESS(process.GetTotalSystemResourceSize() > 0, svc::ResultInvalidState());

            /* Verify that the region is in range. */
            auto &page_table = process.GetPageTable();
            R_UNLESS(page_table.IsInAliasRegion(address, size), svc::ResultInvalidMemoryRegion());

            /* Map the memory. */
            R_TRY(page_table.MapPhysicalMemory(address, size));

            R_SUCCEED();
        }

        Result UnmapPhysicalMemory(uintptr_t address, size_t size) {
            /* Validate address / size. */
            const size_t min_alignment = Kernel::GetMemoryManager().GetMinimumAlignment(GetCurrentProcess().GetMemoryPool());
            R_UNLESS(util::IsAligned(address, min_alignment), svc::ResultInvalidAddress());
            R_UNLESS(util::IsAligned(size,    min_alignment), svc::ResultInvalidSize());
            R_UNLESS(size > 0,                                svc::ResultInvalidSize());
            R_UNLESS((address < address + size),              svc::ResultInvalidMemoryRegion());

            /* Verify that the process has system resource. */
            auto &process = GetCurrentProcess();
            R_UNLESS(process.GetTotalSystemResourceSize() > 0, svc::ResultInvalidState());

            /* Verify that the region is in range. */
            auto &page_table = process.GetPageTable();
            R_UNLESS(page_table.IsInAliasRegion(address, size), svc::ResultInvalidMemoryRegion());

            /* Unmap the memory. */
            R_TRY(page_table.UnmapPhysicalMemory(address, size));

            R_SUCCEED();
        }

        Result MapPhysicalMemoryUnsafe(uintptr_t address, size_t size) {
            /* Validate address / size. */
            R_UNLESS(util::IsAligned(address, PageSize), svc::ResultInvalidAddress());
            R_UNLESS(util::IsAligned(size,    PageSize), svc::ResultInvalidSize());
            R_UNLESS(size > 0,                           svc::ResultInvalidSize());
            R_UNLESS((address < address + size),         svc::ResultInvalidCurrentMemory());

            /* Verify that the region is in range. */
            auto &process    = GetCurrentProcess();
            auto &page_table = process.GetPageTable();
            R_UNLESS(page_table.IsInUnsafeAliasRegion(address, size), svc::ResultInvalidMemoryRegion());

            /* Verify that the process isn't already using the unsafe pool. */
            R_UNLESS(process.GetMemoryPool() != KMemoryManager::Pool_Unsafe, svc::ResultInvalidMemoryPool());

            /* Map the memory. */
            {
                const Result result = page_table.MapPhysicalMemoryUnsafe(address, size);
                #if defined(MESOSPHERE_BUILD_FOR_DEBUGGING)
                if (R_FAILED(result)) {
                    /* Research aid: shows up in modules as os OutOfMemory (0x1003). */
                    MESOSPHERE_LOG("MapPhysicalMemoryUnsafe(%lx, %lx) for %s failed %08x: unsafe %lx/%lx, unsafe pool size %lx free %lx\n",
                                   address, size, process.GetName(), result.GetValue(),
                                   Kernel::GetUnsafeMemory().GetCurrentSize(), Kernel::GetUnsafeMemory().GetLimitSize(),
                                   Kernel::GetMemoryManager().GetSize(KMemoryManager::Pool_Unsafe), Kernel::GetMemoryManager().GetFreeSize(KMemoryManager::Pool_Unsafe));
                }
                #endif
                R_TRY(result);
            }

            R_SUCCEED();
        }

        Result UnmapPhysicalMemoryUnsafe(uintptr_t address, size_t size) {
            /* Validate address / size. */
            R_UNLESS(util::IsAligned(address, PageSize), svc::ResultInvalidAddress());
            R_UNLESS(util::IsAligned(size,    PageSize), svc::ResultInvalidSize());
            R_UNLESS(size > 0,                           svc::ResultInvalidSize());
            R_UNLESS((address < address + size),         svc::ResultInvalidCurrentMemory());

            /* Verify that the region is in range. */
            auto &process    = GetCurrentProcess();
            auto &page_table = process.GetPageTable();
            R_UNLESS(page_table.IsInUnsafeAliasRegion(address, size), svc::ResultInvalidMemoryRegion());

            /* Unmap the memory. */
            R_TRY(page_table.UnmapPhysicalMemoryUnsafe(address, size));

            R_SUCCEED();
        }


        #if defined(ATMOSPHERE_BOARD_QEMU_VIRT)
        /* [S2] Map or unmap pages in the calling server's remote region, paid for by a client process. */
        Result UpdateRemoteMemory(ams::svc::Handle process_handle, uintptr_t address, size_t size, bool map) {
            R_UNLESS(util::IsAligned(address, PageSize), svc::ResultInvalidAddress());
            R_UNLESS(util::IsAligned(size,    PageSize), svc::ResultInvalidSize());
            R_UNLESS(size > 0,                           svc::ResultInvalidSize());
            R_UNLESS((address < address + size),         svc::ResultInvalidMemoryRegion());

            auto &page_table = GetCurrentProcess().GetPageTable();
            R_UNLESS(page_table.IsInAliasRegion(address, size), svc::ResultInvalidMemoryRegion());

            KScopedAutoObject client = GetCurrentProcess().GetHandleTable().GetObject<KProcess>(process_handle);
            R_UNLESS(client.IsNotNull(), svc::ResultInvalidHandle());

            if (map) {
                R_RETURN(page_table.MapPhysicalMemory(address, size, client.GetPointerUnsafe()));
            } else {
                R_RETURN(page_table.UnmapPhysicalMemory(address, size, client.GetPointerUnsafe()));
            }
        }

        /* [S2] 0x87/0x88 are unnamed on SwitchBrew. [NOT STOCK] Inferred from gsv1, their only caller: it commits   */
        /* and releases its own address ranges with them, so they behave like Map/UnmapPhysicalMemory for a process */
        /* without system resource.                                                                                */
        Result UpdateOwnMemory(uintptr_t address, size_t size, bool map) {
            R_UNLESS(util::IsAligned(address, PageSize), svc::ResultInvalidAddress());
            R_UNLESS(util::IsAligned(size,    PageSize), svc::ResultInvalidSize());
            R_UNLESS(size > 0,                           svc::ResultInvalidSize());
            R_UNLESS((address < address + size),         svc::ResultInvalidMemoryRegion());

            auto &page_table = GetCurrentProcess().GetPageTable();
            const Result result = !page_table.IsInAliasRegion(address, size) ? Result(svc::ResultInvalidMemoryRegion()) :
                                  map ? page_table.MapPhysicalMemory(address, size) : page_table.UnmapPhysicalMemory(address, size);
            if (R_FAILED(result)) {
                MESOSPHERE_LOG("svc 0x%x(%lx, %lx) for %s failed %08x\n", map ? 0x87 : 0x88, address, size, GetCurrentProcess().GetName(), result.GetValue());
            }
            R_RETURN(result);
        }
        #endif

    }

    /* =============================    64 ABI    ============================= */

    #if defined(ATMOSPHERE_BOARD_QEMU_VIRT)
    Result MapRemoteMemory64(ams::svc::Handle process_handle, ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(UpdateRemoteMemory(process_handle, address, size, true));
    }

    Result UnmapRemoteMemory64(ams::svc::Handle process_handle, ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(UpdateRemoteMemory(process_handle, address, size, false));
    }

    Result MapPhysicalMemory8764(ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(UpdateOwnMemory(address, size, true));
    }

    Result UnmapPhysicalMemory8864(ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(UpdateOwnMemory(address, size, false));
    }
    #endif

    Result SetHeapSize64(ams::svc::Address *out_address, ams::svc::Size size) {
        static_assert(sizeof(*out_address) == sizeof(uintptr_t));
        R_RETURN(SetHeapSize(reinterpret_cast<uintptr_t *>(out_address), size));
    }

    Result MapPhysicalMemory64(ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(MapPhysicalMemory(address, size));
    }

    Result UnmapPhysicalMemory64(ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(UnmapPhysicalMemory(address, size));
    }

    Result MapPhysicalMemoryUnsafe64(ams::svc::Address address, ams::svc::Size size) {
        #if defined(MESOSPHERE_BUILD_FOR_DEBUGGING)
        const Result result = MapPhysicalMemoryUnsafe(address, size);
        if (R_FAILED(result)) {
            MESOSPHERE_LOG("svcMapPhysicalMemoryUnsafe(%lx, %lx) for %s: %08x\n", static_cast<uintptr_t>(address), static_cast<size_t>(size), GetCurrentProcess().GetName(), result.GetValue());
        }
        R_RETURN(result);
        #else
        R_RETURN(MapPhysicalMemoryUnsafe(address, size));
        #endif
    }

    Result UnmapPhysicalMemoryUnsafe64(ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(UnmapPhysicalMemoryUnsafe(address, size));
    }

    Result SetUnsafeLimit64(ams::svc::Size limit) {
        R_RETURN(SetUnsafeLimit(limit));
    }

    /* ============================= 64From32 ABI ============================= */

    Result SetHeapSize64From32(ams::svc::Address *out_address, ams::svc::Size size) {
        static_assert(sizeof(*out_address) == sizeof(uintptr_t));
        R_RETURN(SetHeapSize(reinterpret_cast<uintptr_t *>(out_address), size));
    }

    Result MapPhysicalMemory64From32(ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(MapPhysicalMemory(address, size));
    }

    Result UnmapPhysicalMemory64From32(ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(UnmapPhysicalMemory(address, size));
    }

    Result MapPhysicalMemoryUnsafe64From32(ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(MapPhysicalMemoryUnsafe(address, size));
    }

    Result UnmapPhysicalMemoryUnsafe64From32(ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(UnmapPhysicalMemoryUnsafe(address, size));
    }

    Result SetUnsafeLimit64From32(ams::svc::Size limit) {
        R_RETURN(SetUnsafeLimit(limit));
    }

    #if defined(ATMOSPHERE_BOARD_QEMU_VIRT)
    Result MapRemoteMemory64From32(ams::svc::Handle process_handle, ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(UpdateRemoteMemory(process_handle, address, size, true));
    }

    Result UnmapRemoteMemory64From32(ams::svc::Handle process_handle, ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(UpdateRemoteMemory(process_handle, address, size, false));
    }

    Result MapPhysicalMemory8764From32(ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(UpdateOwnMemory(address, size, true));
    }

    Result UnmapPhysicalMemory8864From32(ams::svc::Address address, ams::svc::Size size) {
        R_RETURN(UpdateOwnMemory(address, size, false));
    }
    #endif

}
