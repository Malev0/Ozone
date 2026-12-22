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

/* [NOT STOCK] LayeredFS, as kaiHEN gives it to a console: the SD card's /kaihen/contents/<id> */
/* replaces and adds files of a game's RomFS and ExeFS. kaiHEN patches the running FS for this; */
/* here it is a part of FS. The RomFS composer and the ExeFS rules are kaiHEN's own (kaihen/). */
namespace ams::fssrv::emu {

    /* Lays the mods of a game over its RomFS. The storage stays as it is when there are none, */
    /* and when they cannot be read.                                                           */
    void ApplyDataMods(std::shared_ptr<fs::IStorage> *storage, ncm::ProgramId program_id);

    /* The same for the code files that the loader reads. */
    void ApplyCodeMods(std::shared_ptr<fs::fsa::IFileSystem> *fs, ncm::ProgramId program_id);

}
