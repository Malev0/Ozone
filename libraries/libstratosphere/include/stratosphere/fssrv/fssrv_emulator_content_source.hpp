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
#include <vapours.hpp>
#include <stratosphere/fs/fsa/fs_ifilesystem.hpp>
#include <stratosphere/ncm/ncm_ids.hpp>
#include <stratosphere/ncm/ncm_storage_id.hpp>
#include <stratosphere/fs/fs_bis.hpp>

namespace ams::fssrv::emu {

    /* Where the file system proxy gets content from when running under the research emulator.    */
    /* Nintendo's FS resolves a program to an NCA on a BIS partition and mounts its sections; this */
    /* interface stands in for that content layer, so the service layer above it stays the same    */
    /* as the content source changes (host files now, NAND images and NCAs later).                 */
    class IContentSource {
        public:
            virtual ~IContentSource() { /* ... */ }

            /* The code (ExeFS) file system of a program. */
            virtual Result OpenCodeFileSystem(std::shared_ptr<fs::fsa::IFileSystem> *out, ncm::ProgramId program_id, ncm::StorageId storage_id) = 0;

            /* Read-only RomFS image of a system data title. */
            virtual Result OpenDataFile(std::unique_ptr<fs::fsa::IFile> *out, ncm::DataId id, ncm::StorageId storage_id) = 0;

            /* The SD card's file system. */
            virtual Result OpenSdCardFileSystem(std::shared_ptr<fs::fsa::IFileSystem> *out) = 0;

            /* A FAT BIS partition (CalibrationFile, SafeMode, System, User), as plaintext. */
            virtual Result OpenBisFileSystem(std::shared_ptr<fs::fsa::IFileSystem> *out, fs::BisPartitionId id) = 0;

            /* A raw BIS partition (such as DeviceTreeBlob), as a read-only file over its contents. */
            virtual Result OpenBisPartitionFile(std::unique_ptr<fs::fsa::IFile> *out, fs::BisPartitionId id) = 0;

            /* [NOT STOCK] The card slot is a host file (an XCI dump); a console has a slot with a card */
            /* in it. The defaults describe an empty slot.                                             */
            virtual bool IsGameCardEjectRequested() { return false; }
            virtual Result OpenGameCardImage(std::unique_ptr<fs::fsa::IFile> *out) {
                AMS_UNUSED(out);
                R_THROW(fs::ResultTargetNotFound());
            }
    };

    void SetContentSource(IContentSource *source);
    IContentSource *GetContentSource();

    /* [NOT STOCK] Brings the card slot up to date with the host: inserts a card whose image has     */
    /* appeared and ejects one on request. A console gets this from the slot's detect switch.        */
    void UpdateGameCardSlot();

}
