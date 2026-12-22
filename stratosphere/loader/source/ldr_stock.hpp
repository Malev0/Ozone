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

/*
 * Ounce loads programs the way stock firmware does: only from the code file system
 * (no sdmc exefs override, no exefs_patches, no no_aslr) and without any Atmosphere
 * command. Debug builds that define AMS_OUNCE_RESEARCH_PATCHES (see
 * build-ounce-module.sh) get those Atmosphere features back for research boots.
 */
#if defined(AMS_OUNCE_RESEARCH_PATCHES) && !defined(AMS_BUILD_FOR_DEBUGGING)
#error "AMS_OUNCE_RESEARCH_PATCHES requires a debug build"
#endif

#if defined(ATMOSPHERE_BOARD_NINTENDO_OUNCE) && !defined(AMS_OUNCE_RESEARCH_PATCHES)
#define AMS_LDR_STOCK_BEHAVIOR
#endif
