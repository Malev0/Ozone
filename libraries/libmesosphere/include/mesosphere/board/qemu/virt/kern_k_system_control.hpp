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
#include <mesosphere/kern_common.hpp>
#include <mesosphere/kern_k_system_control_base.hpp>

namespace ams::kern::board::qemu::virt {

    class KSystemControl : public KSystemControlBase {
        public:
            /* Provisional pool sizes. SVC 0x90 draws from SystemNonSecure
             * independently of the application pool used by 0x48. The console
             * has 12 GiB and its real split is not known. The applet pool
             * must hold HOME (a 328 MiB heap block on top of its code) and Overlay
             * (a 154 MiB heap) together. A Switch 1 application expects the 3285 MiB of
             * that console, and the compatibility modules take their heap from the rest.
             * Everything but the application pool stays fixed as the DRAM size changes:
             * 1536 MiB applet, 256 MiB unsafe system, and 1536 MiB for the system pool,
             * kernel and carveout. */
            class Init : public KSystemControlBase::Init {
                public:
                    static size_t GetRealMemorySize();
                    static size_t GetIntendedMemorySize() { return GetRealMemorySize(); }
                    static size_t GetApplicationPoolSize() { return GetIntendedMemorySize() - 3328_MB; }
                    static size_t GetAppletPoolSize() { return 1536_MB; }
                    static size_t GetMinimumNonSecureSystemPoolSize() { return 256_MB; }
            };
        public:
            /* User access. */
            static void CallSecureMonitorFromUser(ams::svc::lp64::SecureMonitorArguments *args);
    };

}