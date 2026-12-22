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
#include "spl_secure_monitor_manager.hpp"

#if defined(ATMOSPHERE_BOARD_NINTENDO_OUNCE)
namespace ams::spl::impl {

    struct OunceDeviceId {
        u8 bytes[0xD];
    };

}

#define AMS_SPL_I_OUNCE_GENERAL_EXTENSION(C, H) \
    AMS_SF_METHOD_INFO(C, H, 2, Result, GetDeviceId, (sf::Out<spl::impl::OunceDeviceId> out), (out)) \
    AMS_SF_METHOD_INFO(C, H, 4, Result, GetCommand4Value, (sf::Out<u32> out), (out)) \
    AMS_SF_METHOD_INFO(C, H, 5, Result, GetConfigWithBuffer, (const sf::OutPointerBuffer &out, u32 which), (out, which)) \
    AMS_SF_METHOD_INFO(C, H, 2002, Result, GcUnknown2002, (const sf::OutPointerBuffer &out, const sf::InPointerBuffer &in1, const sf::InPointerBuffer &in2, const sf::InPointerBuffer &in3, u32 value), (out, in1, in2, in3, value)) \
    AMS_SF_METHOD_INFO(C, H, 6000, Result, NvUnknown6000, (u32 engine), (engine)) \
    AMS_SF_METHOD_INFO(C, H, 6002, Result, NvUnknown6002, (), ())

AMS_SF_DEFINE_INTERFACE_WITH_BASE(ams::spl::impl, IOunceGeneralInterface, ::ams::spl::impl::IGeneralInterface, AMS_SPL_I_OUNCE_GENERAL_EXTENSION, 0x127DDBD0)
#endif

namespace ams::spl {

    #if defined(ATMOSPHERE_BOARD_NINTENDO_OUNCE)
    using GeneralServiceInterface = spl::impl::IOunceGeneralInterface;
    #else
    using GeneralServiceInterface = spl::impl::IGeneralInterface;
    #endif

    class GeneralService {
        protected:
            SecureMonitorManager &m_manager;
        public:
            explicit GeneralService(SecureMonitorManager *manager) : m_manager(*manager) { /* ... */ }
        public:
            /* Actual commands. */
            Result GetConfig(sf::Out<u64> out, u32 key) {
                R_RETURN(m_manager.GetConfig(out.GetPointer(), static_cast<spl::ConfigItem>(key)));
            }

            Result ModularExponentiate(const sf::OutPointerBuffer &out, const sf::InPointerBuffer &base, const sf::InPointerBuffer &exp, const sf::InPointerBuffer &mod) {
                R_RETURN(m_manager.ModularExponentiate(out.GetPointer(), out.GetSize(), base.GetPointer(), base.GetSize(), exp.GetPointer(), exp.GetSize(), mod.GetPointer(), mod.GetSize()));
            }

            Result SetConfig(u32 key, u64 value) {
                R_RETURN(m_manager.SetConfig(static_cast<spl::ConfigItem>(key), value));
            }

            Result GenerateRandomBytes(const sf::OutPointerBuffer &out) {
                R_RETURN(m_manager.GenerateRandomBytes(out.GetPointer(), out.GetSize()));
            }

            #if defined(ATMOSPHERE_BOARD_NINTENDO_OUNCE)
            Result GetDeviceId(sf::Out<spl::impl::OunceDeviceId> out) {
                /* The virtual console has no provisioned device ID. */
                out.SetValue({});
                R_SUCCEED();
            }

            Result GetCommand4Value(sf::Out<u32> out) {
                /* The documented retail reply is normally zero. */
                out.SetValue(0);
                R_SUCCEED();
            }

            /* GetConfig, with the value at the start of a zero-filled buffer. */
            Result GetConfigWithBuffer(const sf::OutPointerBuffer &out, u32 which) {
                u64 value = 0;
                R_TRY(m_manager.GetConfig(std::addressof(value), static_cast<spl::ConfigItem>(which)));

                std::memset(out.GetPointer(), 0, out.GetSize());
                std::memcpy(out.GetPointer(), std::addressof(value), std::min(out.GetSize(), sizeof(value)));
                R_SUCCEED();
            }

            /* spl:nv (host1x, tsec). 6000 takes one u32 and returns nothing: host1x sends 1 and tsec 4 */
            /* during start-up, right after handing their DRAM carveout to the hardware. 6001 takes a  */
            /* u32 and a buffer, 6002 nothing. What the secure monitor does for them is not known yet. */
            Result NvUnknown6000(u32 engine) {
                char buf[0x40];
                const int len = util::TSNPrintf(buf, sizeof(buf), "[spl:nv] 6000(%u)\n", engine);
                static_cast<void>(svc::OutputDebugString(buf, len));
                R_SUCCEED();
            }

            /* spl:gc 2002, the first request gc makes at start-up (buffer attributes 0xA, 0x9, 0x9,  */
            /* 0x9 and a u32, read from gc's proxy; only the result is read back). At boot gc sends  */
            /* 0x60 bytes, a 12-byte and a 16-byte value, with key index 0, and wants 0x60 bytes     */
            /* back: an AES-GCM decryption (nonce, tag) with a key the secure monitor holds, which   */
            /* the emulator does not have. The inputs are logged and the output is zeroed.           */
            Result GcUnknown2002(const sf::OutPointerBuffer &out, const sf::InPointerBuffer &in1, const sf::InPointerBuffer &in2, const sf::InPointerBuffer &in3, u32 value) {
                char buf[0x100];
                int len = util::TSNPrintf(buf, sizeof(buf), "[spl:gc] 2002(value 0x%x, in sizes 0x%zx 0x%zx 0x%zx, out size 0x%zx)\n", value, in1.GetSize(), in2.GetSize(), in3.GetSize(), out.GetSize());
                static_cast<void>(svc::OutputDebugString(buf, len));
                const sf::InPointerBuffer *ins[] = { std::addressof(in1), std::addressof(in2), std::addressof(in3) };
                for (int i = 0; i < 3; ++i) {
                    const u8 *p = ins[i]->GetPointer();
                    len = util::TSNPrintf(buf, sizeof(buf), "[spl:gc]   in%d:", i + 1);
                    for (size_t j = 0; j < std::min<size_t>(ins[i]->GetSize(), 16); ++j) {
                        len += util::TSNPrintf(buf + len, sizeof(buf) - len, " %02x", p[j]);
                    }
                    len += util::TSNPrintf(buf + len, sizeof(buf) - len, "\n");
                    static_cast<void>(svc::OutputDebugString(buf, len));
                }
                std::memset(out.GetPointer(), 0, out.GetSize());
                R_SUCCEED();
            }

            Result NvUnknown6002() {
                static_cast<void>(svc::OutputDebugString("[spl:nv] 6002()\n", 16));
                R_SUCCEED();
            }
            #endif

            Result IsDevelopment(sf::Out<bool> is_dev) {
                R_RETURN(m_manager.IsDevelopment(is_dev.GetPointer()));
            }

            Result SetBootReason(BootReasonValue boot_reason) {
                R_RETURN(m_manager.SetBootReason(boot_reason));
            }

            Result GetBootReason(sf::Out<BootReasonValue> out) {
                R_RETURN(m_manager.GetBootReason(out.GetPointer()));
            }
    };
    static_assert(spl::impl::IsIGeneralInterface<GeneralService>);

}
