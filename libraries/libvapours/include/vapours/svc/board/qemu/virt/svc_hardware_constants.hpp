/*
 * Copyright (c) Atmosphère-NX
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License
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
#include <vapours/svc/svc_types_common.hpp>

namespace ams::svc::board::qemu::virt {

    /*
     * The Switch 2 system counter runs at 31.25 MHz and the firmware's modules
     * convert time with that rate, so the emulator's counter (QEMU -cpu
     * ...,cntfrq=31250000) and the kernel use it too.
     */
    constexpr inline const s64 TicksPerSecond = 31'250'000;

}
