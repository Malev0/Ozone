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

namespace ams::spl {

    namespace {

        enum class InitializeMode {
            None,
            General,
            Crypto,
            Ssl,
            Es,
            Fs,
            Manu
        };

        constinit os::SdkMutex g_mutex;
        constinit s32 g_initialize_count = 0;
        constinit InitializeMode g_initialize_mode = InitializeMode::None;

        #if defined(ATMOSPHERE_BOARD_NINTENDO_OUNCE)
        /* libnx sends the Switch 1 IDs, some of which are other commands on Switch 2 (2 is GetDeviceId), */
        /* so these go to our spl's own range. The layouts are the Switch 1 ones.                           */
        constexpr u32 CommandBase = spl::impl::OunceEmulatorFsCommandBase;

        struct KeyBytes { u8 data[0x10]; };

        KeyBytes ToKeyBytes(const void *p) {
            KeyBytes k;
            std::memcpy(std::addressof(k), p, sizeof(k));
            return k;
        }

        struct KeySourceIn { KeyBytes source; u32 generation; u32 option; };
        struct KeyAndSourceIn { KeyBytes access_key; KeyBytes source; };
        struct KeySourceSlotIn { KeyBytes access_key; KeyBytes source; u32 slot; };
        struct KeySlotIn { KeyBytes key; u32 slot; };

        /* 2, 12, 14: key source, generation, option -> key. */
        Result KeyFromSource(u32 id, const void *source, u32 generation, u32 option, void *out) {
            const KeySourceIn in = { ToKeyBytes(source), generation, option };
            R_RETURN(serviceDispatchInOut(splCryptoGetServiceSession(), CommandBase + id, in, *static_cast<KeyBytes *>(out)));
        }

        Result splCryptoGenerateAesKek(const void *source, u32 generation, u32 option, void *out)     { R_RETURN(KeyFromSource(2, source, generation, option, out)); }
        Result splFsGenerateSpecificAesKey(const void *source, u32 generation, u32 option, void *out) { R_RETURN(KeyFromSource(12, source, generation, option, out)); }
        Result splCryptoDecryptAesKey(const void *source, u32 generation, u32 option, void *out)      { R_RETURN(KeyFromSource(14, source, generation, option, out)); }

        Result splCryptoLoadAesKey(const void *access_key, const void *source, u32 slot) {
            const KeySourceSlotIn in = { ToKeyBytes(access_key), ToKeyBytes(source), slot };
            R_RETURN(serviceDispatchIn(splCryptoGetServiceSession(), CommandBase + 3, in));
        }

        Result splCryptoGenerateAesKey(const void *access_key, const void *source, void *out) {
            const KeyAndSourceIn in = { ToKeyBytes(access_key), ToKeyBytes(source) };
            R_RETURN(serviceDispatchInOut(splCryptoGetServiceSession(), CommandBase + 4, in, *static_cast<KeyBytes *>(out)));
        }

        Result splCryptoCryptAesCtr(const void *src, void *dst, size_t size, u32 slot, const void *ctr) {
            const KeySlotIn in = { ToKeyBytes(ctr), slot };
            R_RETURN(serviceDispatchIn(splCryptoGetServiceSession(), CommandBase + 15, in,
                .buffer_attrs = {
                    SfBufferAttr_HipcMapAlias | SfBufferAttr_Out | SfBufferAttr_HipcMapTransferAllowsNonSecure,
                    SfBufferAttr_HipcMapAlias | SfBufferAttr_In  | SfBufferAttr_HipcMapTransferAllowsNonSecure,
                },
                .buffers = { { dst, size }, { src, size } },
            ));
        }

        Result splFsLoadTitlekey(const void *access_key, u32 slot) {
            const KeySlotIn in = { ToKeyBytes(access_key), slot };
            R_RETURN(serviceDispatchIn(splCryptoGetServiceSession(), CommandBase + 19, in));
        }
        #else
        constexpr u32 CommandBase = 0;
        #endif

        Result AllocateAesKeySlotImpl(s32 *out) {
            R_RETURN(serviceDispatchOut(splCryptoGetServiceSession(), CommandBase + 21, *out));
        }

        Result DeallocateAesKeySlotImpl(s32 slot) {
            R_RETURN(serviceDispatchIn(splCryptoGetServiceSession(), CommandBase + 22, slot));
        }

        Result GetAesKeySlotAvailableEventImpl(os::NativeHandle *out) {
            R_RETURN(serviceDispatch(splCryptoGetServiceSession(), CommandBase + 23,
                .out_handle_attrs = { SfOutHandleAttr_HipcCopy },
                .out_handles = out,
            ));
        }

        void GetAesKeySlotAvailableEvent(os::SystemEvent *out) {
            /* Get event handle. */
            os::NativeHandle handle;
            R_ABORT_UNLESS(GetAesKeySlotAvailableEventImpl(std::addressof(handle)));

            /* Attach to event. */
            out->AttachReadableHandle(handle, true, os::EventClearMode_ManualClear);
        }

        template<typename F>
        Result WaitAvailableKeySlotAndExecute(F f) {
            os::SystemEvent event;
            auto is_event_initialized = false;
            while (true) {
                R_TRY_CATCH(static_cast<::ams::Result>(f())) {
                    R_CATCH(spl::ResultNoAvailableKeySlot) {
                        if (!is_event_initialized) {
                            GetAesKeySlotAvailableEvent(std::addressof(event));
                            is_event_initialized = true;
                        }
                        event.Wait();
                        continue;
                    }
                } R_END_TRY_CATCH;

                R_SUCCEED();
            }
        }

        template<typename F>
        void Initialize(InitializeMode mode, F f) {
            std::scoped_lock lk(g_mutex);

            AMS_ASSERT(g_initialize_count >= 0);
            AMS_ABORT_UNLESS(mode != InitializeMode::None);

            if (g_initialize_count == 0) {
                AMS_ABORT_UNLESS(g_initialize_mode == InitializeMode::None);
                f();
                g_initialize_mode = mode;
            } else {
                AMS_ABORT_UNLESS(g_initialize_mode == mode);
            }

            ++g_initialize_count;
        }

    }

    void Initialize() {
        return Initialize(InitializeMode::General, [&]() {
            R_ABORT_UNLESS(splInitialize());
        });
    }

    void InitializeForCrypto() {
        return Initialize(InitializeMode::Crypto, [&]() {
            R_ABORT_UNLESS(splCryptoInitialize());
        });
    }

    void InitializeForSsl() {
        return Initialize(InitializeMode::Ssl, [&]() {
            R_ABORT_UNLESS(splSslInitialize());
        });
    }

    void InitializeForEs() {
        return Initialize(InitializeMode::Es, [&]() {
            R_ABORT_UNLESS(splEsInitialize());
        });
    }

    void InitializeForFs() {
        return Initialize(InitializeMode::Fs, [&]() {
            R_ABORT_UNLESS(splFsInitialize());
        });
    }

    void InitializeForManu() {
        return Initialize(InitializeMode::Manu, [&]() {
            R_ABORT_UNLESS(splManuInitialize());
        });
    }

    void Finalize() {
        std::scoped_lock lk(g_mutex);
        AMS_ASSERT(g_initialize_count > 0);
        AMS_ABORT_UNLESS(g_initialize_mode != InitializeMode::None);

        if ((--g_initialize_count) == 0) {
            switch (g_initialize_mode) {
                case InitializeMode::General: splExit();       break;
                case InitializeMode::Crypto:  splCryptoExit(); break;
                case InitializeMode::Ssl:     splSslExit();    break;
                case InitializeMode::Es:      splEsExit();     break;
                case InitializeMode::Fs:      splFsExit();     break;
                case InitializeMode::Manu:    splManuExit();   break;
                AMS_UNREACHABLE_DEFAULT_CASE();
            }
            g_initialize_mode = InitializeMode::None;
        }
    }

    Result AllocateAesKeySlot(s32 *out_slot) {
        R_RETURN(WaitAvailableKeySlotAndExecute([&]() -> Result {
            R_RETURN(AllocateAesKeySlotImpl(out_slot));
        }));
    }

    Result DeallocateAesKeySlot(s32 slot) {
        R_RETURN(DeallocateAesKeySlotImpl(slot));
    }

    Result GenerateAesKek(AccessKey *access_key, const void *key_source, size_t key_source_size, s32 generation, u32 option) {
        AMS_ASSERT(key_source_size == sizeof(KeySource));
        AMS_UNUSED(key_source_size);

        R_RETURN(splCryptoGenerateAesKek(key_source, generation, option, static_cast<void *>(access_key)));
    }

    Result LoadAesKey(s32 slot, const AccessKey &access_key, const void *key_source, size_t key_source_size) {
        AMS_ASSERT(key_source_size == sizeof(KeySource));
        AMS_UNUSED(key_source_size);

        R_RETURN(splCryptoLoadAesKey(std::addressof(access_key), key_source, static_cast<u32>(slot)));
    }

    Result GenerateAesKey(void *dst, size_t dst_size, const AccessKey &access_key, const void *key_source, size_t key_source_size) {
        AMS_ASSERT(dst_size >= crypto::AesEncryptor128::KeySize);
        AMS_ASSERT(key_source_size == sizeof(KeySource));
        AMS_UNUSED(dst_size, key_source_size);

        R_RETURN(WaitAvailableKeySlotAndExecute([&]() -> Result {
            R_RETURN(splCryptoGenerateAesKey(std::addressof(access_key), key_source, dst));
        }));
    }

    Result GenerateSpecificAesKey(void *dst, size_t dst_size, const void *key_source, size_t key_source_size, s32 generation, u32 option) {
        AMS_ASSERT(dst_size >= crypto::AesEncryptor128::KeySize);
        AMS_ASSERT(key_source_size == sizeof(KeySource));
        AMS_UNUSED(dst_size, key_source_size);

        R_RETURN(splFsGenerateSpecificAesKey(key_source, static_cast<u32>(generation), option, dst));
    }

    Result ComputeCtr(void *dst, size_t dst_size, s32 slot, const void *src, size_t src_size, const void *iv, size_t iv_size) {
        AMS_ASSERT(iv_size >= 0x10);
        AMS_ASSERT(dst_size >= src_size);
        AMS_UNUSED(dst_size, iv_size);

        R_RETURN(splCryptoCryptAesCtr(src, dst, src_size, static_cast<s32>(slot), iv));
    }

    Result DecryptAesKey(void *dst, size_t dst_size, const void *key_source, size_t key_source_size, s32 generation, u32 option) {
        AMS_ASSERT(dst_size >= crypto::AesEncryptor128::KeySize);
        AMS_ASSERT(key_source_size == sizeof(KeySource));
        AMS_UNUSED(dst_size, key_source_size);

        R_RETURN(WaitAvailableKeySlotAndExecute([&]() -> Result {
            R_RETURN(splCryptoDecryptAesKey(key_source, static_cast<u32>(generation), option, dst));
        }));
    }

    Result GetConfig(u64 *out, ConfigItem item) {
        R_RETURN(splGetConfig(static_cast<::SplConfigItem>(item), out));
    }

    Result SetConfig(ConfigItem item, u64 v) {
        R_RETURN(splSetConfig(static_cast<::SplConfigItem>(item), v));
    }

    bool IsDevelopment() {
        bool is_dev;
        R_ABORT_UNLESS(splIsDevelopment(std::addressof(is_dev)));
        return is_dev;
    }

    MemoryArrangement GetMemoryArrangement() {
        u64 mode = 0;
        R_ABORT_UNLESS(spl::GetConfig(std::addressof(mode), spl::ConfigItem::MemoryMode));
        switch (mode & 0x3F) {
            case 2:
                return MemoryArrangement_StandardForAppletDev;
            case 3:
                return MemoryArrangement_StandardForSystemDev;
            case 17:
                return MemoryArrangement_Expanded;
            case 18:
                return MemoryArrangement_ExpandedForAppletDev;
            default:
                return MemoryArrangement_Standard;
        }
    }

    Result SetBootReason(BootReasonValue boot_reason) {
        static_assert(sizeof(boot_reason) == sizeof(u32));

        u32 v;
        std::memcpy(std::addressof(v), std::addressof(boot_reason), sizeof(v));

        R_RETURN(splSetBootReason(v));
    }

    Result GetBootReason(BootReasonValue *out) {
        static_assert(sizeof(*out) == sizeof(u32));

        u32 v;
        R_TRY(splGetBootReason(std::addressof(v)));

        std::memcpy(out, std::addressof(v), sizeof(*out));
        R_SUCCEED();
    }

    SocType GetSocType() {
        switch (GetHardwareType()) {
            case HardwareType::Icosa:
            case HardwareType::Copper:
                return SocType_Erista;
            case HardwareType::Hoag:
            case HardwareType::Iowa:
            case HardwareType::Aula:
                return SocType_Mariko;
            AMS_UNREACHABLE_DEFAULT_CASE();
        }
    }

    Result GetPackage2Hash(void *dst, size_t dst_size) {
        AMS_ASSERT(dst_size >= crypto::Sha256Generator::HashSize);
        AMS_UNUSED(dst_size);
        R_RETURN(splFsGetPackage2Hash(dst));
    }

    Result GenerateRandomBytes(void *out, size_t buffer_size) {
        R_RETURN(splGetRandomBytes(out, buffer_size));
    }

    Result LoadPreparedAesKey(s32 slot, const AccessKey &access_key) {
        if (g_initialize_mode == InitializeMode::Fs) {
            R_RETURN(splFsLoadTitlekey(std::addressof(access_key), static_cast<u32>(slot)));
        } else {
            /* TODO: libnx binding not available. */
            /* R_RETURN(splEsLoadTitlekey(std::addressof(access_key), static_cast<u32>(slot))); */
            AMS_ABORT_UNLESS(false);
        }
    }

}
