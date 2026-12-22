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
#include "spl_general_service.hpp"

#if defined(ATMOSPHERE_BOARD_NINTENDO_OUNCE)

/* Switch 2's spl:mig (capsrv, settings, migration, nfc, pctl).                                       */
/*                                                                                                    */
/* Read from the clients: the command ids, argument layouts and buffer attributes, the key slot      */
/* commands 8000-8002 (clients wait on 8002's event and retry when 8000 fails with NoAvailableKeySlot), */
/* and the order of use: allocate a slot, load a key into it (8003, 8007-8010), use it (8004 or 8006), */
/* free it.                                                                                           */
/* Inferred: 8004 is a CMAC (16 bytes out) and 8006 is AES-CTR, as on Switch 1; the last argument of  */
/* the load commands is a key generation (0, or 0x11 from migration). No client is seen using 8005,   */
/* 8011 or 8012, which are taken to load keys because their layout matches the others'. How the       */
/* secure monitor derives the key of each load command, and what 8003's flag selects, is not known.   */
namespace ams::spl::impl {

    struct OunceKeySource256 {
        u8 data[0x20];
    };

    /* Structs, so that the layout is exactly what the clients send. */
    struct OunceLoadKeyWithFlagArgs {
        OunceKeySource256 key_source;
        u8 flag;
        u8 reserved[3];
        s32 keyslot;
        u32 generation;
    };
    static_assert(sizeof(OunceLoadKeyWithFlagArgs) == 0x2C);

    struct OunceLoadKey256Args {
        OunceKeySource256 key_source;
        s32 keyslot;
        u32 generation;
    };
    static_assert(sizeof(OunceLoadKey256Args) == 0x28);

    struct OunceLoadKey128Args {
        u8 key_source[0x10];
        s32 keyslot;
        u32 generation;
    };
    static_assert(sizeof(OunceLoadKey128Args) == 0x18);

}

#define AMS_SPL_I_OUNCE_MIG_EXTENSION(C, H) \
    AMS_SF_METHOD_INFO(C, H, 8000, Result, AllocateAesKeySlot,          (sf::Out<s32> out_keyslot),                                                                                             (out_keyslot))              \
    AMS_SF_METHOD_INFO(C, H, 8001, Result, DeallocateAesKeySlot,        (s32 keyslot),                                                                                                          (keyslot))                  \
    AMS_SF_METHOD_INFO(C, H, 8002, Result, GetAesKeySlotAvailableEvent, (sf::OutCopyHandle out_hnd),                                                                                            (out_hnd))                  \
    AMS_SF_METHOD_INFO(C, H, 8003, Result, LoadKey8003,                 (const spl::impl::OunceLoadKeyWithFlagArgs &args),                                                                      (args))                     \
    AMS_SF_METHOD_INFO(C, H, 8004, Result, ComputeCmac,                 (const sf::OutPointerBuffer &out, s32 keyslot, const sf::InPointerBuffer &in),                                          (out, keyslot, in))         \
    AMS_SF_METHOD_INFO(C, H, 8005, Result, LoadKey8005,                 (const spl::impl::OunceLoadKey256Args &args),                                                                           (args))                     \
    AMS_SF_METHOD_INFO(C, H, 8006, Result, ComputeCtr,                  (const sf::OutNonSecureBuffer &out_buf, s32 keyslot, const sf::InNonSecureBuffer &in_buf, const sf::InPointerBuffer &iv), (out_buf, keyslot, in_buf, iv)) \
    AMS_SF_METHOD_INFO(C, H, 8007, Result, LoadKey8007,                 (const spl::impl::OunceLoadKey128Args &args),                                                                           (args))                     \
    AMS_SF_METHOD_INFO(C, H, 8008, Result, LoadKey8008,                 (const spl::impl::OunceLoadKey128Args &args),                                                                           (args))                     \
    AMS_SF_METHOD_INFO(C, H, 8009, Result, LoadKey8009,                 (const spl::impl::OunceLoadKey128Args &args),                                                                           (args))                     \
    AMS_SF_METHOD_INFO(C, H, 8010, Result, LoadKey8010,                 (const spl::impl::OunceLoadKey128Args &args),                                                                           (args))                     \
    AMS_SF_METHOD_INFO(C, H, 8011, Result, LoadKey8011,                 (const spl::impl::OunceLoadKey256Args &args),                                                                           (args))                     \
    AMS_SF_METHOD_INFO(C, H, 8012, Result, LoadKey8012,                 (const spl::impl::OunceLoadKey256Args &args),                                                                           (args))

AMS_SF_DEFINE_INTERFACE_WITH_BASE(ams::spl::impl, IOunceMigInterface, ::ams::spl::impl::IOunceGeneralInterface, AMS_SPL_I_OUNCE_MIG_EXTENSION, 0x127DDBD2)

namespace ams::spl {

    class MigService : public GeneralService {
        public:
            explicit MigService(SecureMonitorManager *manager) : GeneralService(manager) { /* ... */ }

            ~MigService() {
                /* Free the key slots the session still holds. */
                m_manager.DeallocateAesKeySlots(this);
            }
        private:
            /* DEVIATION: these are NOT the console's keys. The console derives them from keys only its secure */
            /* monitor holds, which this system does not have and does not try to get. The slot is given an    */
            /* emulator-local key instead: a public hash of the command and its arguments. So what is signed   */
            /* or encrypted here verifies and decrypts here, but it is not authentic (anyone can compute it),  */
            /* a console will not accept it, and data from a console will not verify here.                     */
            Result LoadEmulatorLocalKey(s32 keyslot, u32 command, const void *key_source, size_t key_source_size, u32 generation, u32 flag) {
                struct {
                    char label[0x20];
                    u32 command;
                    u32 key_source_size;
                    u32 generation;
                    u32 flag;
                    u8 key_source[0x20];
                } input = { .label = "Ozone emulator-local spl:mig", .command = command, .key_source_size = static_cast<u32>(key_source_size), .generation = generation, .flag = flag, .key_source = {} };
                static_assert(sizeof(input) == 0x50);
                AMS_ABORT_UNLESS(key_source_size <= sizeof(input.key_source));
                std::memcpy(input.key_source, key_source, key_source_size);

                u8 hash[crypto::Sha256Generator::HashSize];
                crypto::GenerateSha256(hash, sizeof(hash), std::addressof(input), sizeof(input));

                AccessKey key = {};
                static_assert(sizeof(key) <= sizeof(hash));
                std::memcpy(std::addressof(key), hash, sizeof(key));

                char buf[0x80];
                const int len = util::TSNPrintf(buf, sizeof(buf), "[spl:mig] %u(slot %d, generation %u, flag %u): emulator-local key\n", command, keyslot, generation, flag);
                static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));

                /* This checks that the session owns the slot. */
                R_RETURN(m_manager.LoadPreparedAesKey(keyslot, this, key));
            }

            Result LoadKey256(u32 command, const impl::OunceLoadKey256Args &args) {
                R_RETURN(this->LoadEmulatorLocalKey(args.keyslot, command, args.key_source.data, sizeof(args.key_source.data), args.generation, 0));
            }

            Result LoadKey128(u32 command, const impl::OunceLoadKey128Args &args) {
                R_RETURN(this->LoadEmulatorLocalKey(args.keyslot, command, args.key_source, sizeof(args.key_source), args.generation, 0));
            }
        public:
            Result AllocateAesKeySlot(sf::Out<s32> out_keyslot) {
                R_RETURN(m_manager.AllocateAesKeySlot(out_keyslot.GetPointer(), this));
            }

            Result DeallocateAesKeySlot(s32 keyslot) {
                R_RETURN(m_manager.DeallocateAesKeySlot(keyslot, this));
            }

            Result GetAesKeySlotAvailableEvent(sf::OutCopyHandle out_hnd) {
                out_hnd.SetValue(m_manager.GetAesKeySlotAvailableEvent()->GetReadableHandle(), false);
                R_SUCCEED();
            }

            Result ComputeCmac(const sf::OutPointerBuffer &out, s32 keyslot, const sf::InPointerBuffer &in) {
                Cmac cmac;
                R_UNLESS(out.GetSize() >= sizeof(cmac), spl::ResultInvalidBufferSize());
                R_TRY(m_manager.ComputeCmac(std::addressof(cmac), keyslot, this, in.GetPointer(), in.GetSize()));

                std::memset(out.GetPointer(), 0, out.GetSize());
                std::memcpy(out.GetPointer(), std::addressof(cmac), sizeof(cmac));
                R_SUCCEED();
            }

            Result ComputeCtr(const sf::OutNonSecureBuffer &out_buf, s32 keyslot, const sf::InNonSecureBuffer &in_buf, const sf::InPointerBuffer &iv) {
                IvCtr iv_ctr;
                R_UNLESS(iv.GetSize() == sizeof(iv_ctr), spl::ResultInvalidBufferSize());
                std::memcpy(std::addressof(iv_ctr), iv.GetPointer(), sizeof(iv_ctr));
                R_RETURN(m_manager.ComputeCtr(out_buf.GetPointer(), out_buf.GetSize(), keyslot, this, in_buf.GetPointer(), in_buf.GetSize(), iv_ctr));
            }

            Result LoadKey8003(const impl::OunceLoadKeyWithFlagArgs &args) {
                R_RETURN(this->LoadEmulatorLocalKey(args.keyslot, 8003, args.key_source.data, sizeof(args.key_source.data), args.generation, args.flag & 1));
            }

            Result LoadKey8005(const impl::OunceLoadKey256Args &args) { R_RETURN(this->LoadKey256(8005, args)); }
            Result LoadKey8007(const impl::OunceLoadKey128Args &args) { R_RETURN(this->LoadKey128(8007, args)); }
            Result LoadKey8008(const impl::OunceLoadKey128Args &args) { R_RETURN(this->LoadKey128(8008, args)); }
            Result LoadKey8009(const impl::OunceLoadKey128Args &args) { R_RETURN(this->LoadKey128(8009, args)); }
            Result LoadKey8010(const impl::OunceLoadKey128Args &args) { R_RETURN(this->LoadKey128(8010, args)); }
            Result LoadKey8011(const impl::OunceLoadKey256Args &args) { R_RETURN(this->LoadKey256(8011, args)); }
            Result LoadKey8012(const impl::OunceLoadKey256Args &args) { R_RETURN(this->LoadKey256(8012, args)); }
    };
    static_assert(spl::impl::IsIOunceMigInterface<MigService>);

}

#endif
