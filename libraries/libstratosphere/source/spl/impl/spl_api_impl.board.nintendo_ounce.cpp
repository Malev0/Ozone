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
#include <vapours/crypto/impl/crypto_ctr_drbg.hpp>
#include "spl_device_address_mapper.hpp"
#include "spl_key_slot_cache.hpp"
#include "spl_ounce_key_engine.hpp"

namespace ams::hos {

    void InitializeVersionInternal(bool allow_approximate);

}

namespace ams::spl::impl {

    namespace {

        /* Drbg type. */
        using Drbg = crypto::impl::CtrDrbg<crypto::AesEncryptor128, AesKeySize, false>;

        /* Global variables. */
        constinit util::TypedStorage<Drbg>            g_drbg = {};
        void InitializeCtrDrbg() {
            u8 seed[Drbg::SeedSize];
            AMS_ABORT_UNLESS(smc::GenerateRandomBytes(seed, sizeof(seed)) == smc::Result::Success);

            util::ConstructAt(g_drbg);
            util::GetReference(g_drbg).Initialize(seed, sizeof(seed), nullptr, 0, nullptr, 0);
        }

        Result GenerateRandomBytesImpl(void *out, size_t size) {
            AMS_ASSERT(size <= Drbg::RequestSizeMax);

            if (!util::GetReference(g_drbg).Generate(out, size, nullptr, 0)) {
                /* We need to reseed. */
                {
                    u8 seed[Drbg::SeedSize];

                    if (smc::Result res = smc::GenerateRandomBytes(seed, sizeof(seed)); res != smc::Result::Success) {
                        R_RETURN(smc::ConvertResult(res));
                    }

                    util::GetReference(g_drbg).Reseed(seed, sizeof(seed), nullptr, 0);
                }
                util::GetReference(g_drbg).Generate(out, size, nullptr, 0);
            }

            R_SUCCEED();
        }
    }

    /* Initialization. */
    void Initialize() {
        /* Initialize the Drbg. */
        InitializeCtrDrbg();
    }

    /* General. */
    Result GetConfig(u64 *out, ConfigItem key) {
        /* Nintendo explicitly blacklists package2 hash, which must be gotten via bespoke api. */
        R_UNLESS(key != ConfigItem::Package2Hash, spl::ResultInvalidArgument());

        smc::Result res = smc::GetConfig(out, 1, key);

        R_RETURN(smc::ConvertResult(res));
    }

    Result SetConfig(ConfigItem key, u64 value) {
        R_TRY(smc::ConvertResult(smc::SetConfig(key, value)));

        R_SUCCEED();
    }

    Result GenerateRandomBytes(void *out, size_t size) {
        for (size_t offset = 0; offset < size; offset += Drbg::RequestSizeMax) {
            R_TRY(GenerateRandomBytesImpl(static_cast<u8 *>(out) + offset, std::min(size - offset, Drbg::RequestSizeMax)));
        }

        R_SUCCEED();
    }

    Result IsDevelopment(bool *out) {
        u64 hardware_state;
        R_TRY(impl::GetConfig(std::addressof(hardware_state), ConfigItem::HardwareState));

        *out = (hardware_state == HardwareState_Development);
        R_SUCCEED();
    }

    /* ------------------------------------------------------------------------------------------ */
    /* Emulator backend: key derivation, key loading, AES-CTR/CMAC and common title keys come      */
    /* from the software key engine (spl_ounce_key_engine), which reads the master keys from the   */
    /* host at run time. Device unique operations (there is no device key) report that the secure  */
    /* monitor does not support them, and name themselves in the kernel debug log. Key-slot        */
    /* bookkeeping and the boot reason are plain state.                                            */
    /* ------------------------------------------------------------------------------------------ */

    namespace {

        void LogUnsupported(const char *name) {
            char msg[0x80];
            const int len = util::TSNPrintf(msg, sizeof(msg), "[spl] %s: no keys on this system, returning SecureMonitorNotSupported\n", name);
            static_cast<void>(svc::OutputDebugString(msg, len));
        }

        constexpr inline s32 KeySlotCount = AesKeySlotCount;
        constinit bool g_key_slot_used[KeySlotCount] = {};
        constinit os::SdkMutex g_key_slot_lock;
        constinit util::TypedStorage<os::SystemEvent> g_key_slot_available_event = {};
        constinit bool g_key_slot_event_initialized = false;

        constinit bool g_boot_reason_set = false;
        constinit BootReasonValue g_boot_reason = {};

    }
    Result ModularExponentiate(void *, size_t, const void *, size_t, const void *, size_t, const void *, size_t) {
        LogUnsupported("ModularExponentiate");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result GenerateAesKek(AccessKey *out, const KeySource &source, u32 generation, u32 option) {
        R_RETURN(ounce::GenerateAesKek(out, source, generation, option));
    }
    Result LoadAesKey(s32 keyslot, const AccessKey &access_key, const KeySource &source) {
        R_RETURN(ounce::LoadAesKey(keyslot, access_key, source));
    }
    Result GenerateAesKey(AesKey *out, const AccessKey &access_key, const KeySource &source) {
        R_RETURN(ounce::GenerateAesKey(out, access_key, source));
    }
    Result DecryptAesKey(AesKey *out, const KeySource &source, u32 generation, u32 option) {
        R_RETURN(ounce::DecryptAesKey(out, source, generation, option));
    }
    Result ComputeCtr(void *dst, size_t dst_size, s32 keyslot, const void *src, size_t src_size, const IvCtr &iv_ctr) {
        R_RETURN(ounce::ComputeCtr(dst, dst_size, keyslot, src, src_size, iv_ctr));
    }
    Result ComputeCmac(Cmac *out, s32 keyslot, const void *data, size_t size) {
        R_RETURN(ounce::ComputeCmac(out, keyslot, data, size));
    }
    Result DecryptDeviceUniqueData(void *, size_t, const void *, size_t, const AccessKey &, const KeySource &, u32) {
        LogUnsupported("DecryptDeviceUniqueData");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result DecryptAndStoreSslClientCertKey(const void *, size_t, const AccessKey &, const KeySource &) {
        LogUnsupported("DecryptAndStoreSslClientCertKey");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result ModularExponentiateWithSslClientCertKey(void *, size_t, const void *, size_t, const void *, size_t) {
        LogUnsupported("ModularExponentiateWithSslClientCertKey");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result LoadEsDeviceKey(const void *, size_t, const AccessKey &, const KeySource &, u32) {
        LogUnsupported("LoadEsDeviceKey");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result PrepareEsTitleKey(AccessKey *, const void *, size_t, const void *, size_t, const void *, size_t, u32) {
        LogUnsupported("PrepareEsTitleKey");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result PrepareCommonEsTitleKey(AccessKey *out, const KeySource &source, u32 generation) {
        R_RETURN(ounce::PrepareCommonEsTitleKey(out, source, generation));
    }
    Result DecryptAndStoreDrmDeviceCertKey(const void *, size_t, const AccessKey &, const KeySource &) {
        LogUnsupported("DecryptAndStoreDrmDeviceCertKey");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result ModularExponentiateWithDrmDeviceCertKey(void *, size_t, const void *, size_t, const void *, size_t) {
        LogUnsupported("ModularExponentiateWithDrmDeviceCertKey");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result PrepareEsArchiveKey(AccessKey *, const void *, size_t, const void *, size_t, const void *, size_t, u32) {
        LogUnsupported("PrepareEsArchiveKey");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result LoadPreparedAesKey(s32 keyslot, const AccessKey &access_key) {
        R_RETURN(ounce::LoadPreparedAesKey(keyslot, access_key));
    }
    Result PrepareEsUnknown2Key(AccessKey *, const void *, size_t, const void *, size_t, const void *, size_t, u32) {
        LogUnsupported("PrepareEsUnknown2Key");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result DecryptAndStoreGcKey(const void *, size_t, const AccessKey &, const KeySource &, u32) {
        LogUnsupported("DecryptAndStoreGcKey");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result DecryptGcMessage(u32 *, void *, size_t, const void *, size_t, const void *, size_t, const void *, size_t) {
        LogUnsupported("DecryptGcMessage");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result GenerateSpecificAesKey(AesKey *, const KeySource &, u32, u32) {
        LogUnsupported("GenerateSpecificAesKey");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result GetPackage2Hash(void *, const size_t) {
        LogUnsupported("GetPackage2Hash");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    Result ReencryptDeviceUniqueData(void *, size_t, const void *, size_t, const AccessKey &, const KeySource &, const AccessKey &, const KeySource &, u32) {
        LogUnsupported("ReencryptDeviceUniqueData");
        R_THROW(spl::ResultSecureMonitorNotSupported());
    }
    /* The slots are virtual, as the secure monitor's are: AesKeySlotMin + index. */
    Result AllocateAesKeySlot(s32 *out_keyslot) {
        std::scoped_lock lk(g_key_slot_lock);
        for (s32 i = 0; i < KeySlotCount; ++i) {
            if (!g_key_slot_used[i]) {
                g_key_slot_used[i] = true;
                ounce::ClearSlot(AesKeySlotMin + i);
                *out_keyslot = AesKeySlotMin + i;
                R_SUCCEED();
            }
        }
        R_THROW(spl::ResultNoAvailableKeySlot());
    }

    Result DeallocateAesKeySlot(s32 keyslot) {
        std::scoped_lock lk(g_key_slot_lock);
        const s32 index = keyslot - AesKeySlotMin;
        R_UNLESS(0 <= index && index < KeySlotCount && g_key_slot_used[index], spl::ResultInvalidKeySlot());
        g_key_slot_used[index] = false;
        ounce::ClearSlot(keyslot);
        GetAesKeySlotAvailableEvent()->Signal();
        R_SUCCEED();
    }

    Result TestAesKeySlot(s32 *out_index, bool *out_virtual, s32 keyslot) {
        std::scoped_lock lk(g_key_slot_lock);
        const s32 index = keyslot - AesKeySlotMin;
        R_UNLESS(0 <= index && index < KeySlotCount && g_key_slot_used[index], spl::ResultInvalidKeySlot());
        *out_index   = index;
        *out_virtual = true;
        R_SUCCEED();
    }

    os::SystemEvent *GetAesKeySlotAvailableEvent() {
        if (!g_key_slot_event_initialized) {
            util::ConstructAt(g_key_slot_available_event, os::EventClearMode_AutoClear, true);
            g_key_slot_event_initialized = true;
        }
        return util::GetPointer(g_key_slot_available_event);
    }

    Result SetBootReason(BootReasonValue boot_reason) {
        R_UNLESS(!g_boot_reason_set, spl::ResultBootReasonAlreadyInitialized());
        g_boot_reason     = boot_reason;
        g_boot_reason_set = true;
        R_SUCCEED();
    }

    Result GetBootReason(BootReasonValue *out) {
        R_UNLESS(g_boot_reason_set, spl::ResultBootReasonNotInitialized());
        *out = g_boot_reason;
        R_SUCCEED();
    }

}
