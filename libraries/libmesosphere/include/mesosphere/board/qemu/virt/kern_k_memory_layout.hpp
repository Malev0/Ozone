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
#include <mesosphere/kern_common.hpp>
#include <mesosphere/kern_k_typed_address.hpp>

namespace ams::kern {

    /* The research emulator runs QEMU virt with its T239 address map (t239-memmap=on): */
    /* DRAM starts at 0x80000000, as on Tegra, and everything below it is device space. */
    constexpr inline KPhysicalAddress MainMemoryAddress = 0x80000000;

    /* DRAM the firmware maps statically (host1x at 0x80c00000, nvkernel at            */
    /* 0x82000000-0x83400000, from the modules' kernel capabilities). QEMU loads the    */
    /* kernel at its end. The console's real carveout layout is not known; this window  */
    /* only has to hold the ranges the firmware declares.                               */
    constexpr inline KPhysicalAddress FirmwareCarveoutEndAddress = 0x84000000;

    /* The emulator's DRAM size is chosen at each cold boot and read from the memory controller */
    /* (KSystemControl::Init). MainMemorySize is only the fallback for a missing value. A      */
    /* console has 12 GB; 24 GB costs 48 MB of page table heap instead of 16 MB for 8 GB.     */
    constexpr inline size_t MainMemorySize    = 8_GB;
    constexpr inline size_t MainMemorySizeMin = 4_GB;
    constexpr inline size_t MainMemorySizeMax = 24_GB;

    constexpr inline u32 MinimumMemoryManagerAlignmentShifts[] = {
        0, 0, 0, 0
    };

}
