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
            /* Provisional pool sizes for the 4 GiB virt layout. SVC 0x90 draws from
             * SystemNonSecure independently of the application pool used by 0x48. */
            class Init : public KSystemControlBase::Init {
                public:
                    static size_t GetApplicationPoolSize() { return 1_GB; }
                    static size_t GetAppletPoolSize() { return 512_MB; }
                    static size_t GetMinimumNonSecureSystemPoolSize() { return 256_MB; }
            };
        public:
            /* User access. */
            static void CallSecureMonitorFromUser(ams::svc::lp64::SecureMonitorArguments *args);
    };

}