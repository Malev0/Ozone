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
#if defined(AMS_OUNCE_BOOT_FATAL_LOG)
#include <stratosphere.hpp>
#include <stratosphere/fatal/impl/fatal_i_service.hpp>

namespace ams::boot::fatal_log {

    namespace {

        class FatalLogService {
            private:
                static Result LogReport(Result error, const sf::ClientProcessId &client_pid, fatal::FatalPolicy policy) {
                    char message[0x80];
                    const int length = util::TSNPrintf(message, sizeof(message), "[fatal:u log] pid %lu result 0x%08x policy %u\n",
                                                       client_pid.GetValue().value, error.GetValue(), static_cast<u32>(policy));
                    if (length > 0) {
                        static_cast<void>(svc::OutputDebugString(message, std::min<size_t>(length, sizeof(message) - 1)));
                    }
                    /* Acknowledge the captured report. */
                    R_SUCCEED();
                }

            public:
                Result ThrowFatal(Result error, const sf::ClientProcessId &client_pid) {
                    R_RETURN(LogReport(error, client_pid, fatal::FatalPolicy_ErrorReportAndErrorScreen));
                }

                Result ThrowFatalWithPolicy(Result error, const sf::ClientProcessId &client_pid, fatal::FatalPolicy policy) {
                    R_RETURN(LogReport(error, client_pid, policy));
                }

                Result ThrowFatalWithCpuContext(Result error, const sf::ClientProcessId &client_pid, fatal::FatalPolicy policy, const fatal::CpuContext &) {
                    R_RETURN(LogReport(error, client_pid, policy));
                }

                Result ThrowFatalWithHashedTraceContext(Result error, const sf::ClientProcessId &client_pid, ncm::ProgramId, const fatal::HashedTraceContext &) {
                    R_RETURN(LogReport(error, client_pid, fatal::FatalPolicy_ErrorScreen));
                }
        };

        static_assert(fatal::impl::IsIService<FatalLogService>);

        constexpr size_t MaxSessions = 4;
        constexpr sm::ServiceName ServiceName = sm::ServiceName::Encode("fatal:u");
        sf::hipc::ServerManager<1, sf::hipc::DefaultServerManagerOptions, MaxSessions> g_server_manager;
        constinit sf::UnmanagedServiceObject<fatal::impl::IService, FatalLogService> g_service;

    }

    namespace {

        /* After the boot settles, ask the debug kernel for every thread's state and call */
        /* stack, so threads stuck waiting on a service or device show where they wait.    */
        #if !defined(AMS_OUNCE_BOOT_THREAD_DUMP_DELAY)
        #define AMS_OUNCE_BOOT_THREAD_DUMP_DELAY 75
        #endif
        constexpr TimeSpan ThreadDumpDelay = TimeSpan::FromSeconds(AMS_OUNCE_BOOT_THREAD_DUMP_DELAY);

        alignas(os::ThreadStackAlignment) constinit u8 g_dump_thread_stack[0x2000];
        constinit os::ThreadType g_dump_thread;

        void DumpThreadsAfterDelay(void *) {
            os::SleepThread(ThreadDumpDelay);
            svc::KernelDebug(svc::KernelDebugType_Thread, static_cast<u64>(-1), 0, 0);
            svc::KernelDebug(svc::KernelDebugType_ThreadCallStack, static_cast<u64>(-1), 0, 0);
            svc::KernelDebug(svc::KernelDebugType_Handle, static_cast<u64>(-1), 0, 0);
            svc::KernelDebug(svc::KernelDebugType_Port, static_cast<u64>(-1), 0, 0);
        }

    }

    Result Register() {
        R_TRY(os::CreateThread(std::addressof(g_dump_thread), DumpThreadsAfterDelay, nullptr, g_dump_thread_stack, sizeof(g_dump_thread_stack), os::LowestThreadPriority));
        os::StartThread(std::addressof(g_dump_thread));

        #if defined(AMS_OUNCE_BOOT_THREAD_DUMP_ONLY)
        /* Leave fatal:u to the firmware's fatal, so the boot matches a normal one. */
        R_SUCCEED();
        #else
        R_RETURN(g_server_manager.RegisterObjectForServer(g_service.GetShared(), ServiceName, MaxSessions));
        #endif
    }

    void Loop() {
        #if defined(AMS_OUNCE_BOOT_THREAD_DUMP_ONLY)
        os::WaitThread(std::addressof(g_dump_thread));
        #else
        g_server_manager.LoopProcess();
        #endif
    }

}
#endif
