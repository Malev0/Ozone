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
#include "spl_ounce_key_engine.hpp"

/* Software key engine for the research emulator, standing where the secure monitor stands on     */
/* hardware. It implements the key derivation Nintendo's secure monitor performs for NCA and      */
/* ticket handling (kek generation, key loading, common title keys), with the derivation          */
/* constants of the Switch 1 platform, which the console's content shares. The master keys are    */
/* never part of any binary: they are read at run time, through semihosting, from the host key    */
/* file (see KeyFilePath). Without that file every operation reports an unsupported secure        */
/* monitor call, as before.                                                                       */
namespace ams::spl::impl::ounce {

    namespace {

        constexpr size_t KeySize = crypto::AesEncryptor128::KeySize;

        /* Key generations the engine can hold (pkg1::KeyGeneration_Max in exosphere). */
        constexpr int GenerationMax = 0x20;

        /* ---- Host file access (ARM semihosting, as the fs module does). ---- */
        ALWAYS_INLINE s64 SemihostingCall(u64 op, const void *param) {
            register u64 x0 __asm__("x0") = op;
            register u64 x1 __asm__("x1") = reinterpret_cast<u64>(param);
            __asm__ __volatile__("hlt #0xf000" : "+r"(x0) : "r"(x1) : "memory");
            return static_cast<s64>(x0);
        }

        s64 HostOpen(const char *path) {
            const u64 params[3] = { reinterpret_cast<u64>(path), 1 /* rb */, std::strlen(path) };
            return SemihostingCall(0x01, params);
        }

        void HostClose(s64 handle) {
            const u64 params[1] = { static_cast<u64>(handle) };
            SemihostingCall(0x02, params);
        }

        /* Returns the number of bytes that could not be read. */
        s64 HostRead(s64 handle, void *dst, size_t size) {
            const u64 params[3] = { static_cast<u64>(handle), reinterpret_cast<u64>(dst), size };
            return SemihostingCall(0x06, params);
        }

        s64 HostLength(s64 handle) {
            const u64 params[1] = { static_cast<u64>(handle) };
            return SemihostingCall(0x0C, params);
        }

        void Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
        void Log(const char *fmt, ...) {
            char buf[0x90];
            std::va_list vl;
            va_start(vl, fmt);
            const int len = util::TVSNPrintf(buf, sizeof(buf), fmt, vl);
            va_end(vl);
            static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
        }

        /* ---- Key store. ---- */
        constinit os::SdkMutex g_lock;
        constinit bool g_loaded = false;
        constinit bool g_have_any_master_key = false;
        constinit u8   g_master_keys[GenerationMax][KeySize] = {};
        constinit bool g_master_key_present[GenerationMax]   = {};

        /* Each slot holds the AES-128 key loaded into it. */
        constinit u8   g_slot_keys[AesKeySlotCount][KeySize] = {};

        constexpr const char DefaultKeyFile[] = "prod.keys";
        constexpr const char ConfigFile[]     = "ounce-hostfs.cfg";

        int HexNibble(char c) {
            if ('0' <= c && c <= '9') { return c - '0'; }
            if ('a' <= c && c <= 'f') { return c - 'a' + 10; }
            if ('A' <= c && c <= 'F') { return c - 'A' + 10; }
            return -1;
        }

        /* Parses "master_key_XX = <32 hex digits>" and ignores every other line. */
        void ParseLine(const char *line, size_t len) {
            constexpr char Prefix[] = "master_key_";
            constexpr size_t PrefixLen = sizeof(Prefix) - 1;
            if (len < PrefixLen + 2 || std::memcmp(line, Prefix, PrefixLen) != 0) {
                return;
            }

            const int hi = HexNibble(line[PrefixLen]);
            const int lo = HexNibble(line[PrefixLen + 1]);
            if (hi < 0 || lo < 0) {
                return;
            }
            const int generation = (hi << 4) | lo;
            if (generation >= GenerationMax) {
                return;
            }

            size_t pos = PrefixLen + 2;
            while (pos < len && (line[pos] == ' ' || line[pos] == '\t')) { ++pos; }
            if (pos >= len || line[pos] != '=') {
                return;
            }
            ++pos;
            while (pos < len && (line[pos] == ' ' || line[pos] == '\t')) { ++pos; }

            u8 key[KeySize];
            for (size_t i = 0; i < KeySize; ++i) {
                if (pos + 2 * i + 1 >= len) {
                    return;
                }
                const int a = HexNibble(line[pos + 2 * i]);
                const int b = HexNibble(line[pos + 2 * i + 1]);
                if (a < 0 || b < 0) {
                    return;
                }
                key[i] = static_cast<u8>((a << 4) | b);
            }

            std::memcpy(g_master_keys[generation], key, KeySize);
            g_master_key_present[generation] = true;
            g_have_any_master_key = true;
            crypto::ClearMemory(key, sizeof(key));
        }

        /* The key file is named by the fourth line of ounce-hostfs.cfg (the first three are fs's), */
        /* or "prod.keys" in QEMU's working directory.                                              */
        void GetKeyFilePath(char *dst, size_t dst_size) {
            util::Strlcpy<char>(dst, DefaultKeyFile, dst_size);

            const s64 handle = HostOpen(ConfigFile);
            if (handle < 0) {
                return;
            }
            ON_SCOPE_EXIT { HostClose(handle); };

            char buf[0x400] = {};
            const s64 size = std::min<s64>(HostLength(handle), sizeof(buf) - 1);
            if (size <= 0 || HostRead(handle, buf, size) != 0) {
                return;
            }

            const char *cur = buf;
            const char *end = buf + size;
            for (int line = 0; line < 3 && cur < end; ++line) {
                while (cur < end && *cur != '\n') { ++cur; }
                if (cur < end) { ++cur; }
            }

            size_t len = 0;
            char path[0x200];
            while (cur < end && *cur != '\n' && *cur != '\r' && len < sizeof(path) - 1) {
                path[len++] = *cur++;
            }
            path[len] = 0;
            if (len > 0) {
                util::Strlcpy<char>(dst, path, dst_size);
            }
        }

        void LoadKeys() {
            if (g_loaded) {
                return;
            }
            g_loaded = true;

            char path[0x200];
            GetKeyFilePath(path, sizeof(path));

            const s64 handle = HostOpen(path);
            if (handle < 0) {
                Log("[spl] key file not found, NCA and ticket keys are unavailable\n");
                return;
            }
            ON_SCOPE_EXIT { HostClose(handle); };

            const s64 total = HostLength(handle);
            char buf[0x400];
            char line[0x100];
            size_t line_len  = 0;
            bool   too_long  = false;
            for (s64 offset = 0; offset < total; ) {
                const size_t chunk = static_cast<size_t>(std::min<s64>(total - offset, sizeof(buf)));
                if (HostRead(handle, buf, chunk) != 0) {
                    break;
                }
                offset += chunk;

                for (size_t i = 0; i < chunk; ++i) {
                    const char c = buf[i];
                    if (c == '\n' || c == '\r') {
                        if (!too_long) {
                            ParseLine(line, line_len);
                        }
                        line_len = 0;
                        too_long = false;
                    } else if (line_len < sizeof(line)) {
                        line[line_len++] = c;
                    } else {
                        too_long = true;
                    }
                }
            }
            if (!too_long && line_len > 0) {
                ParseLine(line, line_len);
            }
            crypto::ClearMemory(buf, sizeof(buf));
            crypto::ClearMemory(line, sizeof(line));

            if (!g_have_any_master_key) {
                Log("[spl] key file has no master keys, NCA and ticket keys are unavailable\n");
            }
        }

        /* Derivation constants (public, from the secure monitor's key hierarchy). */
        enum SealKey {
            SealKey_LoadAesKey = 0,
            SealKey_Count      = 7,
        };

        enum KeyType {
            KeyType_Count = 4,
        };

        constexpr const u8 KeyTypeSources[KeyType_Count][KeySize] = {
            { 0x4D, 0x87, 0x09, 0x86, 0xC4, 0x5D, 0x20, 0x72, 0x2F, 0xBA, 0x10, 0x53, 0xDA, 0x92, 0xE8, 0xA9 },
            { 0x25, 0x03, 0x31, 0xFB, 0x25, 0x26, 0x0B, 0x79, 0x8C, 0x80, 0xD2, 0x69, 0x98, 0xE2, 0x22, 0x77 },
            { 0x76, 0x14, 0x1D, 0x34, 0x93, 0x2D, 0xE1, 0x84, 0x24, 0x7B, 0x66, 0x65, 0x55, 0x04, 0x65, 0x81 },
            { 0xAF, 0x3D, 0xB7, 0xF3, 0x08, 0xA2, 0xD8, 0xA2, 0x08, 0xCA, 0x18, 0xA8, 0x69, 0x46, 0xC9, 0x0B },
        };

        constexpr const u8 SealKeyMasks[SealKey_Count][KeySize] = {
            { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
            { 0xA2, 0xAB, 0xBF, 0x9C, 0x92, 0x2F, 0xBB, 0xE3, 0x78, 0x79, 0x9B, 0xC0, 0xCC, 0xEA, 0xA5, 0x74 },
            { 0x57, 0xE2, 0xD9, 0x45, 0xE4, 0x92, 0xF4, 0xFD, 0xC3, 0xF9, 0x86, 0x38, 0x89, 0x78, 0x9F, 0x3C },
            { 0xE5, 0x4D, 0x9A, 0x02, 0xF0, 0x4F, 0x5F, 0xA8, 0xAD, 0x76, 0x0A, 0xF6, 0x32, 0x95, 0x59, 0xBB },
            { 0x59, 0xD9, 0x31, 0xF4, 0xA7, 0x97, 0xB8, 0x14, 0x40, 0xD6, 0xA2, 0x60, 0x2B, 0xED, 0x15, 0x31 },
            { 0xFD, 0x6A, 0x25, 0xE5, 0xD8, 0x38, 0x7F, 0x91, 0x49, 0xDA, 0xF8, 0x59, 0xA8, 0x28, 0xE6, 0x75 },
            { 0x89, 0x96, 0x43, 0x9A, 0x7C, 0xD5, 0x59, 0x55, 0x24, 0xD5, 0x24, 0x18, 0xAB, 0x6C, 0x04, 0x61 },
        };

        /* Source of the common ES title key encryption key (titlekek). */
        constexpr const u8 EsCommonTitleKeySource[KeySize] = { 0x1E, 0xDC, 0x7B, 0x3B, 0x60, 0xE6, 0xB4, 0xD8, 0x78, 0xB8, 0x17, 0x15, 0x98, 0x5E, 0x62, 0x9B };

        /* The key generation source of spl's GenerateAesKey. */
        constexpr const u8 KeyGenerationSource[KeySize] = { 0x89, 0x61, 0x5E, 0xE0, 0x5C, 0x31, 0xB6, 0x80, 0x5F, 0xE5, 0x8F, 0x3D, 0xA2, 0x4F, 0x7A, 0xA8 };

        /* The source of DecryptAesKey's kek. */
        constexpr const u8 AesKeyDecryptionSource[KeySize] = { 0x11, 0x70, 0x24, 0x2B, 0x48, 0x69, 0x11, 0xF1, 0x11, 0xB0, 0x0C, 0x47, 0x7C, 0xC3, 0xEF, 0x7E };

        void DecryptBlock(void *dst, const void *key, const void *src) {
            crypto::AesDecryptor128 aes;
            aes.Initialize(key, KeySize);
            aes.DecryptBlock(dst, KeySize, src, KeySize);
        }

        /* Prepares the key store and checks that a generation's master key is there. */
        Result GetMasterKey(const u8 **out, int pkg1_generation) {
            LoadKeys();
            R_UNLESS(0 <= pkg1_generation && pkg1_generation < GenerationMax, spl::ResultInvalidArgument());
            R_UNLESS(g_master_key_present[pkg1_generation], spl::ResultSecureMonitorNotSupported());
            *out = g_master_keys[pkg1_generation];
            R_SUCCEED();
        }

        Result GetSlotKey(u8 **out, s32 keyslot) {
            const s32 index = keyslot - AesKeySlotMin;
            R_UNLESS(0 <= index && index < AesKeySlotCount, spl::ResultInvalidKeySlot());
            *out = g_slot_keys[index];
            R_SUCCEED();
        }

    }

    bool AreKeysAvailable() {
        std::scoped_lock lk(g_lock);
        LoadKeys();
        return g_have_any_master_key;
    }

    Result GenerateAesKek(AccessKey *out, const KeySource &source, u32 user_generation, u32 option_value) {
        std::scoped_lock lk(g_lock);

        const int pkg1_generation = std::max<int>(static_cast<int>(user_generation) - 1, 0);
        const util::BitPack32 option = { option_value };
        const bool is_device_unique  = option.Get<util::BitPack32::Field<0,  1, bool>>();
        const u32  key_type          = option.Get<util::BitPack32::Field<1,  4, u32>>();
        const u32  seal_key          = option.Get<util::BitPack32::Field<5,  3, u32>>();
        const u32  reserved          = option.Get<util::BitPack32::Field<8, 24, u32>>();

        R_UNLESS(reserved == 0,                 spl::ResultInvalidArgument());
        R_UNLESS(key_type < KeyType_Count,      spl::ResultInvalidArgument());
        R_UNLESS(seal_key < SealKey_Count,      spl::ResultInvalidArgument());

        /* There are no device keys, no device unique key can be derived. */
        R_UNLESS(!is_device_unique,             spl::ResultSecureMonitorNotSupported());

        const u8 *master;
        R_TRY(GetMasterKey(std::addressof(master), pkg1_generation));

        u8 static_source[KeySize];
        for (size_t i = 0; i < KeySize; ++i) {
            static_source[i] = KeyTypeSources[key_type][i] ^ SealKeyMasks[seal_key][i];
        }

        u8 kek[KeySize];
        DecryptBlock(kek, master, static_source);
        DecryptBlock(out, kek, std::addressof(source));
        crypto::ClearMemory(kek, sizeof(kek));
        R_SUCCEED();
    }

    Result LoadAesKey(s32 keyslot, const AccessKey &access_key, const KeySource &source) {
        std::scoped_lock lk(g_lock);

        u8 *slot_key;
        R_TRY(GetSlotKey(std::addressof(slot_key), keyslot));

        /* The access key is the key encryption key (sealed by the secure monitor on hardware). */
        DecryptBlock(slot_key, std::addressof(access_key), std::addressof(source));
        R_SUCCEED();
    }

    Result GenerateAesKey(AesKey *out, const AccessKey &access_key, const KeySource &source) {
        std::scoped_lock lk(g_lock);

        /* Load the key into a temporary slot with the key generation source, then decrypt. */
        u8 temp[KeySize];
        DecryptBlock(temp, std::addressof(access_key), KeyGenerationSource);
        DecryptBlock(out, temp, std::addressof(source));
        crypto::ClearMemory(temp, sizeof(temp));
        R_SUCCEED();
    }

    Result DecryptAesKey(AesKey *out, const KeySource &source, u32 generation, u32 option) {
        AccessKey access_key;
        KeySource decryption_source;
        std::memcpy(decryption_source.data, AesKeyDecryptionSource, sizeof(decryption_source.data));
        R_TRY(GenerateAesKek(std::addressof(access_key), decryption_source, generation, option));
        R_RETURN(GenerateAesKey(out, access_key, source));
    }

    Result ComputeCtr(void *dst, size_t dst_size, s32 keyslot, const void *src, size_t src_size, const IvCtr &iv_ctr) {
        R_SUCCEED_IF(src_size == 0);
        R_UNLESS(src_size <= dst_size,                                    spl::ResultInvalidBufferSize());
        R_UNLESS(util::IsAligned(src_size, crypto::AesEncryptor128::BlockSize), spl::ResultInvalidBufferSize());

        u8 key[KeySize];
        {
            std::scoped_lock lk(g_lock);
            u8 *slot_key;
            R_TRY(GetSlotKey(std::addressof(slot_key), keyslot));
            std::memcpy(key, slot_key, sizeof(key));
        }
        crypto::EncryptAes128Ctr(dst, dst_size, key, sizeof(key), iv_ctr.data, sizeof(iv_ctr.data), src, src_size);
        crypto::ClearMemory(key, sizeof(key));
        R_SUCCEED();
    }

    Result ComputeCmac(Cmac *out, s32 keyslot, const void *data, size_t size) {
        u8 key[KeySize];
        {
            std::scoped_lock lk(g_lock);
            u8 *slot_key;
            R_TRY(GetSlotKey(std::addressof(slot_key), keyslot));
            std::memcpy(key, slot_key, sizeof(key));
        }
        crypto::GenerateAes128Cmac(out->data, sizeof(out->data), data, size, key, sizeof(key));
        crypto::ClearMemory(key, sizeof(key));
        R_SUCCEED();
    }

    Result LoadPreparedAesKey(s32 keyslot, const AccessKey &access_key) {
        std::scoped_lock lk(g_lock);

        u8 *slot_key;
        R_TRY(GetSlotKey(std::addressof(slot_key), keyslot));
        std::memcpy(slot_key, std::addressof(access_key), KeySize);
        R_SUCCEED();
    }

    Result PrepareCommonEsTitleKey(AccessKey *out, const KeySource &source, u32 generation) {
        std::scoped_lock lk(g_lock);

        const int pkg1_generation = std::max<int>(static_cast<int>(generation) - 1, 0);
        const u8 *master;
        R_TRY(GetMasterKey(std::addressof(master), pkg1_generation));

        /* The common title key kek, then the title key. */
        u8 titlekek[KeySize];
        DecryptBlock(titlekek, master, EsCommonTitleKeySource);
        DecryptBlock(out, titlekek, std::addressof(source));
        crypto::ClearMemory(titlekek, sizeof(titlekek));
        R_SUCCEED();
    }

    void ClearSlot(s32 keyslot) {
        std::scoped_lock lk(g_lock);
        u8 *slot_key;
        if (R_SUCCEEDED(GetSlotKey(std::addressof(slot_key), keyslot))) {
            crypto::ClearMemory(slot_key, KeySize);
        }
    }

}
