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

namespace ams::fssrv::emu {

    /* Save data for the research emulator, stored on the BIS partition of its save data space.   */
    /*                                                                                            */
    /* Layout on the partition (Nintendo's FS uses the same two top-level directories):           */
    /*   /save/<save id>                 the save, as a directory save (committed/working dirs)   */
    /*   /saveMeta/<save id>/extradata   its SaveDataExtraData (0x200 bytes)                      */
    /*   /saveMeta/<save id>/<type>.meta its meta file, such as the thumbnail                     */
    /* System saves are named by their fixed id. The others get the next free id, and are found   */
    /* by the attribute in their extra data (Nintendo's FS keeps an index for this).              */
    /* Temporary saves are below /temp, and those on the SD card below /Nintendo.                 */
    /* The console stores each save as a single journaled save file with the extra data in its    */
    /* header; that container format is not reimplemented yet.                                    */

    Result CreateSaveData(const fs::SaveDataAttribute &attribute, const fs::SaveDataCreationInfo &creation_info, const fs::SaveDataMetaInfo &meta_info = {});

    /* The id of the save with an attribute; ResultTargetNotFound without one. */
    Result GetSaveDataId(fs::SaveDataId *out, fs::SaveDataSpaceId space_id, const fs::SaveDataAttribute &attribute);

    /* The directory that holds a save's meta files. */
    Result OpenSaveDataMetaDirectory(std::shared_ptr<fs::fsa::IFileSystem> *out, fs::SaveDataSpaceId space_id, const fs::SaveDataAttribute &attribute);
    Result OpenSaveData(std::shared_ptr<fs::fsa::IFileSystem> *out, fs::SaveDataSpaceId space_id, const fs::SaveDataAttribute &attribute);
    Result DeleteSaveData(fs::SaveDataSpaceId space_id, fs::SaveDataId save_id);

    /* With no space id, every save data space is searched, as fsp-srv's by-id commands do. */
    Result ReadSaveDataExtraData(fs::SaveDataExtraData *out, util::optional<fs::SaveDataSpaceId> space_id, fs::SaveDataId save_id);
    Result WriteSaveDataExtraData(fs::SaveDataSpaceId space_id, fs::SaveDataId save_id, const fs::SaveDataExtraData &extra_data);

    /* Directory saves have no fixed capacity, so extending one only records the new sizes. */
    Result ExtendSaveData(fs::SaveDataSpaceId space_id, fs::SaveDataId save_id, s64 available_size, s64 journal_size);

    /* Free space of the partition that holds a save data space. */
    Result GetFreeSpaceSizeForSaveData(s64 *out, fs::SaveDataSpaceId space_id);

    /* Lists the saves in a space that a filter selects, as the save data indexer's search does. */
    /* The first `skip` matches are passed over, so a reader can continue where it stopped.     */
    Result FindSaveData(s64 *out_count, fs::SaveDataInfo *out, size_t max_count, fs::SaveDataSpaceId space_id, const fs::SaveDataFilter &filter, s64 skip = 0);

    /* fsp-srv's ISaveDataInfoReader: walks the saves a filter selects in one space. */
    class SaveDataInfoReader {
        private:
            fs::SaveDataSpaceId m_space_id;
            fs::SaveDataFilter m_filter;
            s64 m_read;
        public:
            SaveDataInfoReader(fs::SaveDataSpaceId space_id, const fs::SaveDataFilter &filter) : m_space_id(space_id), m_filter(filter), m_read(0) { /* ... */ }

            Result Read(ams::sf::Out<s64> out_count, const ams::sf::OutBuffer &out_entries);
    };
    static_assert(fssrv::sf::IsISaveDataInfoReader<SaveDataInfoReader>);

}
