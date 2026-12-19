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

namespace ams::boot2 {

    /* On Ounce we run Nintendo's own boot2 (boot2.ProdBoot) unmodified, as stock pm does, */
    /* instead of Atmosphère's reimplementation of its launch sequence. */

    namespace {

        constexpr inline ncm::SystemProgramId OunceBoot2ProgramId = { 0x0400000000000008ul };

    }

    void LaunchPreSdCardBootProgramsAndBoot2() {
        /* This code is normally run by PM. */
        os::ProcessId process_id = os::InvalidProcessId;
        R_ABORT_UNLESS(pm::shell::LaunchProgram(std::addressof(process_id), ncm::ProgramLocation::Make(OunceBoot2ProgramId, ncm::StorageId::BuiltInSystem), 0));
    }

    void LaunchPostSdCardBootPrograms() {
        /* Nintendo's boot2 launches the remaining programs itself. */
        AMS_ABORT("LaunchPostSdCardBootPrograms is not used on Ounce");
    }

}
