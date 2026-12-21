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

/* The NCA side of FS for the research emulator: opens installed content (NCAs in the content   */
/* storages) the way NcaFileSystemService does, with the library's NCA drivers, keys from spl,   */
/* program locations from lr and external (ticket) keys registered by es.                       */
namespace ams::fssrv::emu {

    /* Content storage roots, with concatenation files presented as files. */
    Result OpenContentStorageRoot(std::shared_ptr<fs::fsa::IFileSystem> *out, fs::ContentStorageId id);

    /* A file system of the NCA at a content path ("@UserContent:/registered/...") of the given proxy type. */
    Result OpenFileSystemByContentPath(std::shared_ptr<fs::fsa::IFileSystem> *out, const char *path, u32 proxy_type);

    /* The data (RomFS) section of the NCA at a content path. */
    Result OpenDataStorageByContentPath(std::shared_ptr<fs::IStorage> *out, const char *path);

    /* Programs installed on a storage: code (ExeFS), other sections, and RomFS, patched when an update exists. */
    Result OpenCodeFileSystemOfProgram(std::shared_ptr<fs::fsa::IFileSystem> *out, ncm::ProgramId program_id, ncm::StorageId storage_id);
    Result OpenFileSystemOfProgram(std::shared_ptr<fs::fsa::IFileSystem> *out, ncm::ProgramId program_id, ncm::StorageId storage_id, u32 proxy_type, bool with_patch);
    Result OpenDataStorageOfProgram(std::shared_ptr<fs::IStorage> *out, ncm::ProgramId program_id, ncm::StorageId storage_id, bool with_patch);
    Result OpenPatchDataStorageOfProgram(std::shared_ptr<fs::IStorage> *out, ncm::ProgramId program_id, ncm::StorageId storage_id);
    Result OpenDataStorageOfDataId(std::shared_ptr<fs::IStorage> *out, ncm::DataId data_id, ncm::StorageId storage_id);

    /* Rights ids. */
    Result GetRightsIdOfProgram(fs::RightsId *out, ncm::ProgramId program_id, ncm::StorageId storage_id);
    Result GetProgramIdByContentPath(ncm::ProgramId *out, const char *path);
    Result GetRightsIdByContentPath(fs::RightsId *out, u8 *out_key_generation, const char *path);

    /* External keys (tickets). */
    Result RegisterExternalKey(const fs::RightsId &rights_id, const spl::AccessKey &access_key);
    Result UnregisterExternalKey(const fs::RightsId &rights_id);
    Result UnregisterAllExternalKeys();

    /* Whether paths with a content mount name are handled here. */
    bool IsContentPath(const char *path);

}
