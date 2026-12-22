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
#include <mesosphere.hpp>
#include "kern_secure_monitor.hpp"

namespace ams::kern::board::qemu::virt::smc {

    namespace {

        enum UserFunctionId : u32 {
            UserFunctionId_SetConfig                       = 0xC3000401,
            UserFunctionId_GetConfig                       = 0xC3000002,
            UserFunctionId_GetResult                       = 0xC3000003,
            UserFunctionId_GetResultData                   = 0xC3000404,
            UserFunctionId_ModularExponentiate             = 0xC3000E05,
            UserFunctionId_GenerateRandomBytes             = 0xC3000006,
            UserFunctionId_GenerateAesKek                  = 0xC3000007,
            UserFunctionId_LoadAesKey                      = 0xC3000008,
            UserFunctionId_ComputeAes                      = 0xC3000009,
            UserFunctionId_GenerateSpecificAesKey          = 0xC300000A,
            UserFunctionId_ComputeCmac                     = 0xC300040B,
            UserFunctionId_ReencryptDeviceUniqueData       = 0xC300D60C,
            UserFunctionId_DecryptDeviceUniqueData         = 0xC300100D,
            UserFunctionId_ModularExponentiateByStorageKey = 0xC300060F,
            UserFunctionId_PrepareEsDeviceUniqueKey        = 0xC3000610,
            UserFunctionId_LoadPreparedAesKey              = 0xC3000011,
            UserFunctionId_PrepareEsCommonTitleKey         = 0xC3000012,
        };

    }

    namespace {

        /* Values reported for configuration items. */
        bool GetConfigValue(u64 *out, u64 item) {
            switch (item) {
                case static_cast<u64>(ConfigItem::ExosphereApiVersion):
                    *out = (static_cast<u64>(ATMOSPHERE_RELEASE_VERSION_MAJOR & 0xFF) << 56) |
                           (static_cast<u64>(ATMOSPHERE_RELEASE_VERSION_MINOR & 0xFF) << 48) |
                           (static_cast<u64>(ATMOSPHERE_RELEASE_VERSION_MICRO & 0xFF) << 40) |
                           (static_cast<u64>(13)                                      << 32) |
                           (static_cast<u64>(GetTargetFirmware())                     <<  0);
                    return true;
                case static_cast<u64>(ConfigItem::ExosphereSupportedHosVersion):
                    *out = GetTargetFirmware();
                    return true;
                /* What a retail console on 23.0.1 reports. Items 0-64 that are not listed fail with InvalidArgument there. */
                case static_cast<u64>(ConfigItem::SecurityEngineIrqNumber):
                    *out = 0x30;
                    return true;
                case static_cast<u64>(ConfigItem::HardwareType):
                case static_cast<u64>(ConfigItem::MemoryMode):
                case static_cast<u64>(ConfigItem::DeviceUniqueKeyGeneration):
                    *out = 1;
                    return true;
                case static_cast<u64>(ConfigItem::IsRetail):
                    *out = 2;
                    return true;
                case static_cast<u64>(ConfigItem::DeviceId): /* Not provisioned on the virtual console. */
                case static_cast<u64>(ConfigItem::DisableProgramVerification):
                case static_cast<u64>(ConfigItem::IsDebugMode):
                case static_cast<u64>(ConfigItem::KernelConfiguration):
                case static_cast<u64>(ConfigItem::IsQuest):
                case 18:
                case 19:
                case 21: /* Ounce: IsDevelopmentFunctionEnabled. */
                case 22:
                case 32:
                case 33:
                /* Extension items. */
                case static_cast<u64>(ConfigItem::ExosphereNeedsReboot):
                case static_cast<u64>(ConfigItem::ExosphereNeedsShutdown):
                case static_cast<u64>(ConfigItem::ExosphereGitCommitHash):
                case static_cast<u64>(ConfigItem::ExosphereHasRcmBugPatch):
                case static_cast<u64>(ConfigItem::ExosphereBlankProdInfo):
                case static_cast<u64>(ConfigItem::ExosphereAllowCalWrites):
                case static_cast<u64>(ConfigItem::ExosphereEmummcType):
                case static_cast<u64>(ConfigItem::ExospherePayloadAddress):
                case static_cast<u64>(ConfigItem::ExosphereLogConfiguration):
                case static_cast<u64>(ConfigItem::ExosphereForceEnableUsb30):
                    *out = 0;
                    return true;
                default:
                    return false;
            }
        }

    }

    void CallSecureMonitorFromUser(ams::svc::lp64::SecureMonitorArguments *args) {
        MESOSPHERE_LOG("Received SMC [%p %p %p %p] from %s\n", reinterpret_cast<void *>(args->r[0]), reinterpret_cast<void *>(args->r[1]), reinterpret_cast<void *>(args->r[2]), reinterpret_cast<void *>(args->r[3]), GetCurrentProcess().GetName());

        switch (args->r[0]) {
            case UserFunctionId_GetConfig:
                {
                    u64 value = 0;
                    if (GetConfigValue(std::addressof(value), args->r[1])) {
                        args->r[1] = value;
                        args->r[0] = static_cast<u64>(SmcResult::Success);
                    } else {
                        MESOSPHERE_LOG("SMC GetConfig: item %lu, returning InvalidArgument\n", args->r[1]);
                        args->r[0] = static_cast<u64>(SmcResult::InvalidArgument);
                    }
                }
                break;
            case UserFunctionId_SetConfig:
                MESOSPHERE_LOG("SMC SetConfig: item %lu = %p (ignored)\n", args->r[1], reinterpret_cast<void *>(args->r[3]));
                args->r[0] = static_cast<u64>(SmcResult::Success);
                break;
            case UserFunctionId_GenerateRandomBytes:
                {
                    const size_t size = args->r[1];
                    if (size > sizeof(u64) * 7) {
                        args->r[0] = static_cast<u64>(SmcResult::InvalidArgument);
                        break;
                    }
                    u64 random[7];
                    KSystemControl::GenerateRandom(random, util::size(random));
                    std::memcpy(std::addressof(args->r[1]), random, size);
                    args->r[0] = static_cast<u64>(SmcResult::Success);
                }
                break;
            default:
                /* Every other user function needs Switch 2 keys, which this system does not have. */
                MESOSPHERE_LOG("SMC %p: needs keys, returning NotImplemented\n", reinterpret_cast<void *>(args->r[0]));
                args->r[0] = static_cast<u64>(SmcResult::NotImplemented);
                break;
        }
    }

}