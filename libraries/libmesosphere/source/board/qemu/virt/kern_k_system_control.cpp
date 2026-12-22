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
#include "kern_secure_monitor.hpp"

namespace ams::kern::board::qemu::virt {

    namespace {

        /* MC_EMEM_CFG_0 at its Tegra address. Taken to hold the DRAM size in MiB, as on  */
        /* Tegra210 (there in bits 13:0); the T239 field layout is not confirmed.          */
        constexpr uintptr_t MemoryControllerAddress = 0x02c10000;
        constexpr uintptr_t EmemCfgOffset           = 0x50;

        constinit size_t g_memory_size = 0;

        size_t ReadMemorySize() {
            /* The loader calls this with the MMU off. The kernel first calls it after mapping the MC. */
            uintptr_t mc = MemoryControllerAddress;
            if ((cpu::GetSctlrEl1() & 1) != 0) {
                const KMemoryRegion *region = KMemoryLayout::GetPhysicalMemoryRegionTree().FindFirstDerived(KMemoryRegionType_T239MemoryController);
                MESOSPHERE_INIT_ABORT_UNLESS(region != nullptr);
                mc = region->GetPairAddress();
            }

            const size_t size = static_cast<size_t>(*reinterpret_cast<volatile u32 *>(mc + EmemCfgOffset)) << 20;
            const bool valid = MainMemorySizeMin <= size && size <= MainMemorySizeMax && util::IsAligned(size, 1_GB);
            return valid ? size : MainMemorySize;
        }

    }

    size_t KSystemControl::Init::GetRealMemorySize() {
        if (g_memory_size == 0) {
            g_memory_size = ReadMemorySize();
        }
        return g_memory_size;
    }

    /* User access. */
    void KSystemControl::CallSecureMonitorFromUser(ams::svc::lp64::SecureMonitorArguments *args) {
        /* Invoke the secure monitor. */
        return smc::CallSecureMonitorFromUser(args);
    }

}