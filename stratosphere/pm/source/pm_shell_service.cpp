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
#include "pm_shell_service.hpp"
#include "impl/pm_process_manager.hpp"
#include "impl/pm_spec.hpp"

namespace ams::pm {

    /* Overrides for libstratosphere pm::shell commands. */
    namespace shell {

        Result LaunchProgram(os::ProcessId *out_process_id, const ncm::ProgramLocation &loc, u32 launch_flags) {
            const Result result = impl::LaunchProgram(out_process_id, loc, launch_flags);
            #if defined(AMS_BUILD_FOR_DEBUGGING) && defined(ATMOSPHERE_BOARD_NINTENDO_OUNCE)
            if (R_FAILED(result)) {
                char message[128];
                const int length = util::TSNPrintf(message, sizeof(message), "[pm] LaunchProgram(%016" PRIx64 ") failed: 0x%08x\n", static_cast<u64>(loc.program_id), result.GetValue());
                if (length > 0) {
                    static_cast<void>(svc::OutputDebugString(message, std::min<size_t>(length, sizeof(message) - 1)));
                }
            }
            #endif
            R_RETURN(result);
        }

    }

    /* Service command implementations. */
    Result ShellService::LaunchProgram(sf::Out<os::ProcessId> out_process_id, const ncm::ProgramLocation &loc, u32 flags) {
        R_RETURN(pm::shell::LaunchProgram(out_process_id.GetPointer(), loc, flags));
    }

    Result ShellService::TerminateProcess(os::ProcessId process_id) {
        R_RETURN(impl::TerminateProcess(process_id));
    }

    Result ShellService::TerminateProgram(ncm::ProgramId program_id) {
        R_RETURN(impl::TerminateProgram(program_id));
    }

    void ShellService::GetProcessEventHandle(sf::OutCopyHandle out) {
        os::NativeHandle event_handle;
        R_ABORT_UNLESS(impl::GetProcessEventHandle(std::addressof(event_handle)));

        out.SetValue(event_handle, false);
    }

    void ShellService::GetProcessEventInfo(sf::Out<ProcessEventInfo> out) {
        R_ABORT_UNLESS(impl::GetProcessEventInfo(out.GetPointer()));
    }

    Result ShellService::CleanupProcess(os::ProcessId process_id) {
        R_RETURN(impl::CleanupProcess(process_id));
    }

    Result ShellService::ClearExceptionOccurred(os::ProcessId process_id) {
        R_RETURN(impl::ClearExceptionOccurred(process_id));
    }

    void ShellService::NotifyBootFinished() {
        R_ABORT_UNLESS(impl::NotifyBootFinished());
    }

    Result ShellService::GetApplicationProcessIdForShell(sf::Out<os::ProcessId> out) {
        R_RETURN(impl::GetApplicationProcessId(out.GetPointer()));
    }

    Result ShellService::BoostSystemMemoryResourceLimit(u64 boost_size) {
        R_RETURN(impl::BoostSystemMemoryResourceLimit(boost_size));
    }

    Result ShellService::BoostApplicationThreadResourceLimit() {
        R_RETURN(impl::BoostApplicationThreadResourceLimit());
    }

    void ShellService::GetBootFinishedEventHandle(sf::OutCopyHandle out) {
        os::NativeHandle event_handle;
        R_ABORT_UNLESS(impl::GetBootFinishedEventHandle(std::addressof(event_handle)));

        out.SetValue(event_handle, false);
    }

    Result ShellService::BoostSystemThreadResourceLimit() {
        R_RETURN(impl::BoostSystemThreadResourceLimit());
    }

    Result ShellService::LaunchProgramWithAttribute(sf::Out<os::ProcessId> out_process_id, const pm::impl::LaunchProgramWithAttributeArgs &args) {
        if (args.attribute != 0) {
            char message[96];
            const int length = util::TSNPrintf(message, sizeof(message), "[pm] LaunchProgramWithAttribute(%016" PRIx64 ") attribute 0x%08x ignored\n", static_cast<u64>(args.loc.program_id), args.attribute);
            svc::OutputDebugString(message, length);
        }
        R_RETURN(pm::shell::LaunchProgram(out_process_id.GetPointer(), args.loc, args.flags));
    }

    Result ShellService::GetProcessId(sf::Out<os::ProcessId> out, ncm::ProgramId program_id) {
        R_RETURN(impl::GetProcessId(out.GetPointer(), program_id));
    }

}
