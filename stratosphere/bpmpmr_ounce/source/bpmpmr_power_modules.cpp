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
#include "bpmpmr_service.hpp"

/* Registers the psc power modules whose usual owners are replaced or idle on this machine.        */
/* omm's first full-awake request waits for every module other modules depend on, so without these */
/* it never finishes, and omm never handles the HOME button. They have no hardware to manage: each */
/* request is acknowledged at once.                                                                */

namespace ams::bpmpmr {

    namespace {

        constexpr psc::PmModuleId ModuleIds[] = {
            psc::PmModuleId_PcvClock,            /* clkrst, served here. */
            static_cast<psc::PmModuleId>(0x6A),  /* Owner unknown, taken to be the real bpmpmr: Pinmux, I2c and GpioLow depend on it. */
            psc::PmModuleId_Fs,                  /* Our FS does not register. */
            static_cast<psc::PmModuleId>(0x47),  /* sdcard and gc: they stop at fs:stcfg, which our FS does not serve. */
            static_cast<psc::PmModuleId>(0x48),
        };
        constexpr size_t NumModules = util::size(ModuleIds);

        constexpr s32 ThreadPriority = 21;

        alignas(os::ThreadStackAlignment) constinit u8 g_thread_stack[16_KB];
        constinit os::ThreadType g_thread = {};

        void PowerModuleThread(void *) {
            /* This waits until psc is running. */
            R_ABORT_UNLESS(::pscmInitialize());

            static psc::PmModule s_modules[NumModules];
            static os::MultiWaitHolderType s_holders[NumModules];
            static os::MultiWaitType s_multi_wait;

            os::InitializeMultiWait(std::addressof(s_multi_wait));
            for (size_t i = 0; i < NumModules; ++i) {
                if (const auto res = s_modules[i].Initialize(ModuleIds[i], nullptr, 0, os::EventClearMode_ManualClear); R_FAILED(res)) {
                    Log("[bpmpmr] power module %02x: register failed 0x%x\n", static_cast<u32>(ModuleIds[i]), res.GetValue());
                    continue;
                }
                os::InitializeMultiWaitHolder(s_holders + i, s_modules[i].GetEventPointer()->GetBase());
                os::SetMultiWaitHolderUserData(s_holders + i, i);
                os::LinkMultiWaitHolder(std::addressof(s_multi_wait), s_holders + i);
            }
            Log("[bpmpmr] power modules registered\n");

            while (true) {
                const size_t i = os::GetMultiWaitHolderUserData(os::WaitAny(std::addressof(s_multi_wait)));
                s_modules[i].GetEventPointer()->Clear();

                psc::PmState state;
                psc::PmFlagSet flags;
                if (R_SUCCEEDED(s_modules[i].GetRequest(std::addressof(state), std::addressof(flags)))) {
                    const auto res = s_modules[i].Acknowledge(state, ResultSuccess());
                    Log("[bpmpmr] power module %02x: state %d -> 0x%x\n", static_cast<u32>(ModuleIds[i]), static_cast<int>(state), res.GetValue());
                }
            }
        }

    }

    void StartPowerModules() {
        R_ABORT_UNLESS(os::CreateThread(std::addressof(g_thread), PowerModuleThread, nullptr, g_thread_stack, sizeof(g_thread_stack), ThreadPriority));
        os::SetThreadNamePointer(std::addressof(g_thread), "bpmpmr.PowerModules");
        os::StartThread(std::addressof(g_thread));
    }

}
