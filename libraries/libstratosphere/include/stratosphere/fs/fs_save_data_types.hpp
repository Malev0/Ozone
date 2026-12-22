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
#include <stratosphere/fs/fs_common.hpp>

namespace ams::fs {

    /* ACCURATE_TO_VERSION: Unknown */
    using SaveDataId           = u64;
    using SystemSaveDataId     = u64;
    using SystemBcatSaveDataId = SystemSaveDataId;

    enum class SaveDataSpaceId : u8 {
        System       = 0,
        User         = 1,
        SdSystem     = 2,
        Temporary    = 3,
        SdUser       = 4,

        ProperSystem = 100,
        SafeMode     = 101,
    };

    enum class SaveDataType : u8 {
        System     = 0,
        Account    = 1,
        Bcat       = 2,
        Device     = 3,
        Temporary  = 4,
        Cache      = 5,
        SystemBcat = 6,
    };

    enum class SaveDataRank : u8 {
        Primary   = 0,
        Secondary = 1,
    };

    struct UserId {
        u64 data[2];
    };
    static_assert(util::is_pod<UserId>::value);

    constexpr inline bool operator<(const UserId &lhs, const UserId &rhs) {
        if (lhs.data[0] < rhs.data[0]) {
            return true;
        } else if (lhs.data[0] == rhs.data[0] && lhs.data[1] < rhs.data[1]) {
            return true;
        } else {
            return false;
        }
    }

    constexpr inline bool operator==(const UserId &lhs, const UserId &rhs) {
        return lhs.data[0] == rhs.data[0] && lhs.data[1] == rhs.data[1];
    }

    constexpr inline bool operator!=(const UserId &lhs, const UserId &rhs) {
        return !(lhs == rhs);
    }

    constexpr inline SystemSaveDataId InvalidSystemSaveDataId = 0;
    constexpr inline UserId InvalidUserId = {};

    enum SaveDataFlags : u32 {
        SaveDataFlags_None                                                = (0 << 0),
        SaveDataFlags_KeepAfterResettingSystemSaveData                    = (1 << 0),
        SaveDataFlags_KeepAfterRefurbishment                              = (1 << 1),
        SaveDataFlags_KeepAfterResettingSystemSaveDataWithoutUserSaveData = (1 << 2),
        SaveDataFlags_NeedsSecureDelete                                   = (1 << 3),
    };

    enum class SaveDataMetaType : u8 {
        None             = 0,
        Thumbnail        = 1,
        ExtensionContext = 2,
    };

    /* [STOCK] Clients send this after the attribute and creation info. IPC arguments are laid out by ascending */
    /* alignment, so it has to be aligned like those are.                                                       */
    struct alignas(8) SaveDataMetaInfo {
        u32 size;
        SaveDataMetaType type;
        u8 reserved[0xB];
    };
    static_assert(util::is_pod<SaveDataMetaInfo>::value);
    static_assert(sizeof(SaveDataMetaInfo) == 0x10);

    struct SaveDataCreationInfo {
        s64 size;
        s64 journal_size;
        s64 block_size;
        u64 owner_id;
        u32 flags;
        SaveDataSpaceId space_id;
        bool pseudo;
        u8 reserved[0x1A];
    };
    static_assert(util::is_pod<SaveDataCreationInfo>::value);
    static_assert(sizeof(SaveDataCreationInfo) == 0x40);

    struct SaveDataAttribute {
        ncm::ProgramId program_id;
        UserId user_id;
        SystemSaveDataId system_save_data_id;
        SaveDataType type;
        SaveDataRank rank;
        u16 index;
        u8 reserved[0x1C];

        static constexpr SaveDataAttribute Make(ncm::ProgramId program_id, SaveDataType type, UserId user_id, SystemSaveDataId system_save_data_id, u16 index, SaveDataRank rank) {
            return {
                .program_id          = program_id,
                .user_id             = user_id,
                .system_save_data_id = system_save_data_id,
                .type                = type,
                .rank                = rank,
                .index               = index,
            };
        }

        static constexpr SaveDataAttribute Make(ncm::ProgramId program_id, SaveDataType type, UserId user_id, SystemSaveDataId system_save_data_id, u16 index) {
            return Make(program_id, type, user_id, system_save_data_id, index, SaveDataRank::Primary);
        }

        static constexpr SaveDataAttribute Make(ncm::ProgramId program_id, SaveDataType type, UserId user_id, SystemSaveDataId system_save_data_id) {
            return Make(program_id, type, user_id, system_save_data_id, 0, SaveDataRank::Primary);
        }
    };
    static_assert(sizeof(SaveDataAttribute) == 0x40);

    /* CreateSaveDataFileSystemWithCreationInfo2 (fsp-srv 37, 14.0.0+). Layout from how the Switch 2 */
    /* es fills it for its system saves; the fields after is_pseudo are as libnx has them.           */
    struct SaveDataCreationInfo2 : public ams::sf::LargeData {
        u32 version;                  /* 0x00010000 */
        u8 reserved_04[4];
        SaveDataAttribute attribute;  /* 0x08 */
        s64 size;                     /* 0x48 */
        s64 journal_size;             /* 0x50 */
        s64 block_size;               /* 0x58 */
        u64 owner_id;                 /* 0x60 */
        u32 flags;                    /* 0x68 */
        SaveDataSpaceId space_id;     /* 0x6C */
        bool is_pseudo;               /* 0x6D */
        u8 reserved_6e[2];
        bool is_hash_salt_enabled;    /* 0x70 */
        u8 reserved_71[3];
        u8 hash_salt[0x20];           /* 0x74 */
        SaveDataMetaType meta_type;   /* 0x94 */
        u8 reserved_95[3];
        u32 meta_size;                /* 0x98 */
        u8 reserved_9c[0x200 - 0x9C];
    };
    static_assert(util::is_pod<SaveDataCreationInfo2>::value);
    static_assert(sizeof(SaveDataCreationInfo2) == 0x200);
    static_assert(offsetof(SaveDataCreationInfo2, attribute) == 0x08);
    static_assert(offsetof(SaveDataCreationInfo2, size) == 0x48);
    static_assert(offsetof(SaveDataCreationInfo2, space_id) == 0x6C);
    static_assert(offsetof(SaveDataCreationInfo2, meta_size) == 0x98);
    static_assert(std::is_trivially_destructible<SaveDataAttribute>::value);

    constexpr inline bool operator<(const SaveDataAttribute &lhs, const SaveDataAttribute &rhs) {
        return std::tie(lhs.program_id, lhs.user_id, lhs.system_save_data_id, lhs.index, lhs.rank) <
               std::tie(rhs.program_id, rhs.user_id, rhs.system_save_data_id, rhs.index, rhs.rank);
    }

    constexpr inline bool operator==(const SaveDataAttribute &lhs, const SaveDataAttribute &rhs) {
        return std::tie(lhs.program_id, lhs.user_id, lhs.system_save_data_id, lhs.type, lhs.rank, lhs.index) ==
               std::tie(rhs.program_id, rhs.user_id, rhs.system_save_data_id, rhs.type, rhs.rank, rhs.index);
    }

    constexpr inline bool operator!=(const SaveDataAttribute &lhs, const SaveDataAttribute &rhs) {
        return !(lhs == rhs);
    }

    constexpr inline size_t DefaultSaveDataBlockSize = 16_KB;

    struct SaveDataExtraData {
        SaveDataAttribute attr;
        u64 owner_id;
        s64 timestamp;
        u32 flags;
        u8 pad[4];
        s64 available_size;
        s64 journal_size;
        s64 commit_id;
        u8 unused[0x190];
    };
    static_assert(sizeof(SaveDataExtraData) == 0x200);
    static_assert(util::is_pod<SaveDataExtraData>::value);

    /* fsp-srv's search record (FindSaveDataWithFilter, the save data info readers). */
    struct SaveDataInfo {
        SaveDataId save_data_id;
        SaveDataSpaceId space_id;
        SaveDataType type;
        u8 reserved_0a[6];
        UserId user_id;
        SystemSaveDataId system_save_data_id;
        ncm::ProgramId program_id;
        s64 size;
        u16 index;
        SaveDataRank rank;
        u8 reserved_3b[0x25];
    };
    static_assert(util::is_pod<SaveDataInfo>::value);
    static_assert(sizeof(SaveDataInfo) == 0x60);

    /* Which attribute fields a save data search compares. */
    struct SaveDataFilter {
        bool use_program_id;
        bool use_save_data_type;
        bool use_user_id;
        bool use_save_data_id;
        bool use_index;
        SaveDataRank rank;
        u8 reserved_06[2];
        SaveDataAttribute attribute;
    };
    static_assert(util::is_pod<SaveDataFilter>::value);
    static_assert(sizeof(SaveDataFilter) == 0x48);

    struct HashSalt {
        static constexpr size_t Size = 32;

        u8 value[Size];
    };
    static_assert(util::is_pod<HashSalt>::value);
    static_assert(sizeof(HashSalt) == HashSalt::Size);

    using SaveDataHashSalt = util::optional<HashSalt>;

}
