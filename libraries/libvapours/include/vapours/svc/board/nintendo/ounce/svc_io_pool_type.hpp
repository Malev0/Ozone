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

namespace ams::svc::board::nintendo::ounce {

    enum IoPoolType : u32 {
        /* The Switch 2 pcie module creates pool types 0 and 2 (observed). The device tree has */
        /* three PCIe controllers (controller-id 1 to 3); one pool per controller is assumed.   */
        /* The names are not official.                                                          */
        IoPoolType_PcieC1 = 0,
        IoPoolType_PcieC2 = 1,
        IoPoolType_PcieC3 = 2,

        IoPoolType_Count  = 3,
    };

}
