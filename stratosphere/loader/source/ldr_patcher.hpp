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
#include <stratosphere.hpp>
#include "ldr_stock.hpp"

namespace ams::ldr {

    #if !defined(AMS_LDR_STOCK_BEHAVIOR)
    /* Apply IPS patches. */
    void LocateAndApplyIpsPatchesToModule(const u8 *module_id_data, uintptr_t mapped_nso, size_t mapped_size);

    /* Research switch: load a program without ASLR when sdmc:/atmosphere/config/no_aslr/<program id> exists. */
    bool IsAslrDisabledBySdCard(ncm::ProgramId program_id);
    #endif

    #if !defined(ATMOSPHERE_BOARD_NINTENDO_OUNCE)
    /* Apply embedded patches. */
    void ApplyEmbeddedPatchesToModule(const u8 *module_id_data, uintptr_t mapped_nso, size_t mapped_size);
    #endif

}