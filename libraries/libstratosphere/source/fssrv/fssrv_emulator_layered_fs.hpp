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
    void ApplyCodeMods(std::shared_ptr<fs::fsa::IFileSystem> *fs, ncm::ProgramId program_id, fs::ContentAttributes attr);

    /* kaiHEN's own RO in place of the firmware's, and its HEN in place of the migration program, */
    /* as on a console, or the package that SetCodePackage named. Without the files on the SD     */
    /* card, the firmware's programs run.                                                         */
    void ApplySystemCodeOverride(std::shared_ptr<fs::fsa::IFileSystem> *fs, ncm::ProgramId program_id);

    /* The rest is what HEN does to Nintendo's FS by patching it. */

    /* Installs or removes LayeredFS. Installing it reads kaihen.ini's [modules] settings. */
    Result SetLayeredFsEnabled(bool enabled);

    /* While a flag is set, the next game that starts opens the homebrew loader: a Switch 2 game  */
    /* from HEN's package, at its second code mount; a Switch 1 game through its rtld. Zero ends  */
    /* the launch.                                                                                */
    enum HomebrewLaunchFlag : u32 {
        HomebrewLaunchFlag_Armed      = (1u << 0),
        HomebrewLaunchFlag_Package    = (1u << 1),
        HomebrewLaunchFlag_Switch1Game = (1u << 2),
    };
    void SetHomebrewLaunch(u32 flags);
    fssrv::sf::KaihenHomebrewLaunch GetHomebrewLaunch();

    /* The next launch of the program creates its process from a package on the SD card (the    */
    /* second code mount). An empty path ends this.                                             */
    Result SetCodePackage(const char *path, ncm::ProgramId program_id);

    /* Keeps a starting game's composed RomFS until ReleaseMods, and says what its mods are. */
    void KeepMods(fssrv::sf::KaihenModSummary *out, std::shared_ptr<fs::IStorage> storage, Result result);
    void ReleaseMods();

}
