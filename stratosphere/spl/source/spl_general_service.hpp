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
    AMS_SF_METHOD_INFO(C, H, 4, Result, GetCommand4Value, (sf::Out<u32> out), (out))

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
