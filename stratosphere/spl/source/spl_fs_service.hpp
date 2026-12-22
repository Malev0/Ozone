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
#include "spl_crypto_service.hpp"

#if defined(ATMOSPHERE_BOARD_NINTENDO_OUNCE)
#define AMS_SPL_I_OUNCE_FS_EXTENSION(C, H) \
    AMS_SF_METHOD_INFO(C, H, 100002, Result, GenerateAesKek,              (sf::Out<spl::AccessKey> out_access_key, spl::KeySource key_source, u32 generation, u32 option),              (out_access_key, key_source, generation, option)) \
    AMS_SF_METHOD_INFO(C, H, 100003, Result, LoadAesKey,                  (s32 keyslot, spl::AccessKey access_key, spl::KeySource key_source),                                          (keyslot, access_key, key_source))                \
    AMS_SF_METHOD_INFO(C, H, 100004, Result, GenerateAesKey,              (sf::Out<spl::AesKey> out_key, spl::AccessKey access_key, spl::KeySource key_source),                         (out_key, access_key, key_source))                \
    AMS_SF_METHOD_INFO(C, H, 100012, Result, GenerateSpecificAesKey,      (sf::Out<spl::AesKey> out_key, spl::KeySource key_source, u32 generation, u32 which),                         (out_key, key_source, generation, which))         \
    AMS_SF_METHOD_INFO(C, H, 100014, Result, DecryptAesKey,               (sf::Out<spl::AesKey> out_key, spl::KeySource key_source, u32 generation, u32 option),                        (out_key, key_source, generation, option))        \
    AMS_SF_METHOD_INFO(C, H, 100015, Result, ComputeCtr,                  (const sf::OutNonSecureBuffer &out_buf, s32 keyslot, const sf::InNonSecureBuffer &in_buf, spl::IvCtr iv_ctr), (out_buf, keyslot, in_buf, iv_ctr))               \
    AMS_SF_METHOD_INFO(C, H, 100019, Result, LoadPreparedAesKey,          (s32 keyslot, spl::AccessKey access_key),                                                                     (keyslot, access_key))                            \
    AMS_SF_METHOD_INFO(C, H, 100021, Result, AllocateAesKeySlot,          (sf::Out<s32> out_keyslot),                                                                                   (out_keyslot))                                    \
    AMS_SF_METHOD_INFO(C, H, 100022, Result, DeallocateAesKeySlot,        (s32 keyslot),                                                                                                (keyslot))                                        \
    AMS_SF_METHOD_INFO(C, H, 100023, Result, GetAesKeySlotAvailableEvent, (sf::OutCopyHandle out_hnd),                                                                                  (out_hnd))

AMS_SF_DEFINE_INTERFACE_WITH_BASE(ams::spl::impl, IOunceFsInterface, ::ams::spl::impl::IOunceGeneralInterface, AMS_SPL_I_OUNCE_FS_EXTENSION, 0x127DDBD1)
static_assert(ams::spl::impl::OunceEmulatorFsCommandBase == 100000);
#endif

namespace ams::spl {

    class FsService : public CryptoService {
        public:
            explicit FsService(SecureMonitorManager *manager) : CryptoService(manager) { /* ... */ }
        public:
            /* Actual commands. */
            Result DecryptAndStoreGcKeyDeprecated(const sf::InPointerBuffer &src, AccessKey access_key, KeySource key_source, u32 option) {
                R_RETURN(m_manager.DecryptAndStoreGcKey(src.GetPointer(), src.GetSize(), access_key, key_source, option));
            }

            Result DecryptAndStoreGcKey(const sf::InPointerBuffer &src, AccessKey access_key, KeySource key_source) {
                R_RETURN(m_manager.DecryptAndStoreGcKey(src.GetPointer(), src.GetSize(), access_key, key_source, static_cast<u32>(smc::DeviceUniqueDataMode::DecryptAndStoreGcKey)));
            }

            Result DecryptGcMessage(sf::Out<u32> out_size, const sf::OutPointerBuffer &out, const sf::InPointerBuffer &base, const sf::InPointerBuffer &mod, const sf::InPointerBuffer &label_digest) {
                R_RETURN(m_manager.DecryptGcMessage(out_size.GetPointer(), out.GetPointer(), out.GetSize(), base.GetPointer(), base.GetSize(), mod.GetPointer(), mod.GetSize(), label_digest.GetPointer(), label_digest.GetSize()));
            }

            Result GenerateSpecificAesKey(sf::Out<AesKey> out_key, KeySource key_source, u32 generation, u32 which) {
                R_RETURN(m_manager.GenerateSpecificAesKey(out_key.GetPointer(), key_source, generation, which));
            }

            Result LoadPreparedAesKey(s32 keyslot, AccessKey access_key) {
                R_RETURN(m_manager.LoadPreparedAesKey(keyslot, this, access_key));
            }

            Result GetPackage2Hash(const sf::OutPointerBuffer &dst) {
                R_RETURN(m_manager.GetPackage2Hash(dst.GetPointer(), dst.GetSize()));
            }
    };
    static_assert(spl::impl::IsIFsInterface<FsService>);

}
