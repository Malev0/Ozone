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

namespace ams::fs::emu {

    /* The emulated NAND user area: a GPT disk image on the host (built by ounce/tools/mknand),  */
    /* read and written through semihosting. Its FAT partitions are mounted with FatFs, as the   */
    /* console's FS mounts the decrypted BIS partitions.                                        */
    void InitializeNand(const char *image_path);

    bool IsNandAvailable();

    /* The whole image (the console's UserDataRoot), as a read-only file. */
    Result OpenNandImageFile(std::unique_ptr<fs::fsa::IFile> *out);

    /* A FAT BIS partition (CalibrationFile, SafeMode, System, User) as a file system. */
    Result OpenBisFileSystem(std::shared_ptr<fs::fsa::IFileSystem> *out, fs::BisPartitionId id);

}
