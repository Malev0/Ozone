#if defined(AMS_OUNCE_BOOT_KAIHEN)
#include <stratosphere.hpp>

/* [NOT STOCK] Brings kaiHEN up as its bootstrap does on a console: starts HEN, which our FS     */
/* serves from the SD card in place of the migration program, gives it the FS root and a service */
/* manager session, and connects RO to it.                                                       */
namespace ams::boot::kaihen {

    namespace {

        /* kaiHEN's control interface (common/control.h). */
        constexpr u32 HenCommand_AdoptFilesystemRoot = 3;
        constexpr u32 HenCommand_AdoptServiceManager = 11;
        constexpr u32 HenCommand_ReleaseControlPort  = 13;
        constexpr u32 RoCommand_AdoptControlSession  = 65001;

        constexpr u32 HenCommand_ConfigureGame        = 4;
        constexpr u32 HenCommand_AdoptGameHandles0    = 5;
        constexpr u32 HenCommand_AdoptGameHandles1    = 6;
        constexpr u32 HenCommand_StartGameArm         = 7;
        constexpr u32 HenCommand_AdoptLoaderRoot      = 10;
        constexpr u32 HenCommand_TakeBootPlugins      = 26;
        constexpr u32 HenCommand_ProbeEmulatedFirmware = 65100;

        /* HenGameConfig (common/game_arm.h). It would say where to patch Nintendo's FS; the table's */
        /* value says that this FS is ours (hen/source/emulated_firmware.hpp).                       */
        struct HenGameConfig {
            u64 unused[14];
            u64 table;
            u64 unused2[3];
        };
        static_assert(sizeof(HenGameConfig) == 144);
        constexpr u64 EmulatedFirmwareTable = 0x4e45485f554d4510;

        /* Our FS's own commands. */
        constexpr u32 FsCommand_SetLayeredFsEnabled = 65100;
        constexpr u32 FsCommand_GetProcessHandle    = 65105;
        constexpr u32 FsCommand_OpenLoaderRoot      = 65106;

        constexpr u64 HenProgramId = 0x040000000000003A;
        constexpr const char HenPath[] = "/kaihen/bin/hen/main";

        constinit ::Service g_fs = {};

        os::ThreadType g_thread;
        alignas(os::ThreadStackAlignment) constinit u8 g_thread_stack[16_KB];

        void Report(const char *stage, Result result) {
            char line[0x60];
            const int length = util::TSNPrintf(line, sizeof(line), "[kaihen] %s: 0x%x\n", stage, result.GetValue());
            static_cast<void>(svc::OutputDebugString(line, std::min<size_t>(length, sizeof(line) - 1)));
        }

        Result OpenFileSystemRoot(::Service *out) {
            ::Handle handle;
            R_TRY(::smGetServiceOriginal(std::addressof(handle), ::smEncodeName("fsp-srv")));
            ::serviceCreate(out, handle);

            /* SetCurrentProcess. */
            const u64 pid_placeholder = 0;
            R_RETURN(serviceDispatchIn(out, 1, pid_placeholder, .in_send_pid = true));
        }

        bool HasHen() {
            ::FsFileSystem sd;
            if (R_FAILED(serviceDispatch(std::addressof(g_fs), 18, .out_num_objects = 1, .out_objects = std::addressof(sd.s)))) {
                return false;
            }
            ON_SCOPE_EXIT { ::fsFsClose(std::addressof(sd)); };
            ::FsDirEntryType type;
            return R_SUCCEEDED(::fsFsGetEntryType(std::addressof(sd), HenPath, std::addressof(type))) && type == FsDirEntryType_File;
        }

        /* A session of HEN's own: the process that registers it is the one it looks services up as. */
        Result OpenServiceManager(::Service *out) {
            ::Handle handle;
            R_TRY(::svcConnectToNamedPort(std::addressof(handle), "sm:"));
            ::serviceCreate(out, handle);
            const u64 pid_placeholder = 0;
            R_RETURN(serviceDispatchIn(out, 0, pid_placeholder, .in_send_pid = true));
        }

        Result GiveHandle(::Service *service, u32 command, ::Handle handle) {
            R_RETURN(serviceDispatch(service, command, .in_num_handles = 1, .in_handles = { handle }));
        }

        Result GetService(::Service *out, const char *name) {
            ::Handle handle;
            R_TRY(::smGetServiceOriginal(std::addressof(handle), ::smEncodeName(name)));
            ::serviceCreate(out, handle);
            R_SUCCEED();
        }

        /* The handles are for the parts of HEN that work on a stock FS; those that such an FS alone */
        /* has are filled with one that is at hand.                                                  */
        Result StartGameArm(::Service *hen) {
            const HenGameConfig config = { .table = EmulatedFirmwareTable };
            R_TRY(serviceDispatchIn(hen, HenCommand_ConfigureGame, config));

            const ::Handle none = g_fs.session;
            R_TRY(serviceDispatch(hen, HenCommand_AdoptGameHandles0, .in_num_handles = 8, .in_handles = { none, none, none, none, none, none, none, none }));

            ::Service monitor, reader, loader_root;
            ::Handle fs_process;
            R_TRY(GetService(std::addressof(monitor), "pm:dmnt"));
            R_TRY(GetService(std::addressof(reader), "ro:dmnt"));
            R_TRY(serviceDispatch(std::addressof(g_fs), FsCommand_GetProcessHandle, .out_handle_attrs = { SfOutHandleAttr_HipcCopy }, .out_handles = std::addressof(fs_process)));
            R_TRY(serviceDispatch(std::addressof(g_fs), FsCommand_OpenLoaderRoot, .out_num_objects = 1, .out_objects = std::addressof(loader_root)));
            R_TRY(serviceDispatch(hen, HenCommand_AdoptGameHandles1, .in_num_handles = 7, .in_handles = { none, none, none, monitor.session, reader.session, fs_process, none }));
            R_TRY(GiveHandle(hen, HenCommand_AdoptLoaderRoot, loader_root.session));

            /* HEN has copies: closing the sessions by CMIF would end them for it. */
            for (const auto handle : { monitor.session, reader.session, fs_process, loader_root.session }) {
                ::svcCloseHandle(handle);
            }
            R_RETURN(GiveHandle(hen, HenCommand_StartGameArm, CUR_PROCESS_HANDLE));
        }

        Result Start() {
            ::Service sm;
            R_TRY(OpenServiceManager(std::addressof(sm)));

            const ::NcmProgramLocation location = { .program_id = HenProgramId, .storageID = NcmStorageId_BuiltInSystem };
            u64 process_id;
            const Result launch_result = ::pmshellLaunchProgram(0, std::addressof(location), std::addressof(process_id));
            Report("start HEN", launch_result);
            R_TRY(launch_result);

            ::Service hen;
            R_TRY(GetService(std::addressof(hen), "mig:usr"));
            R_TRY(GiveHandle(std::addressof(hen), HenCommand_AdoptFilesystemRoot, g_fs.session));
            R_TRY(GiveHandle(std::addressof(hen), HenCommand_AdoptServiceManager, sm.session));
            R_TRY(serviceDispatch(std::addressof(hen), HenCommand_ReleaseControlPort));

            /* RO keeps a copy of the session. */
            ::Service ro;
            R_TRY(GetService(std::addressof(ro), "ldr:ro"));
            const u64 pid_placeholder = 0;
            u64 hen_process_id = 0;
            const Result ro_result = serviceDispatchInOut(std::addressof(ro), RoCommand_AdoptControlSession, pid_placeholder, hen_process_id,
                .in_send_pid = true,
                .in_num_handles = 1,
                .in_handles = { hen.session },
            );
            ::serviceClose(std::addressof(ro));
            Report("connect RO", ro_result);
            R_TRY(ro_result);

            if (R_SUCCEEDED(serviceDispatch(std::addressof(hen), HenCommand_ProbeEmulatedFirmware))) {
                R_TRY(serviceDispatch(std::addressof(hen), HenCommand_TakeBootPlugins));
                Report("start game arming", StartGameArm(std::addressof(hen)));
            } else {
                /* A HEN built for the console only. It must not try to patch our FS. */
                const u32 enabled = 1;
                Report("this HEN has no emulator mode: mods only", serviceDispatchIn(std::addressof(g_fs), FsCommand_SetLayeredFsEnabled, enabled));
            }

            ::svcCloseHandle(hen.session);
            ::svcCloseHandle(sm.session);
            R_SUCCEED();
        }

        void ThreadFunction(void *) {
            if (const Result res = OpenFileSystemRoot(std::addressof(g_fs)); R_FAILED(res)) {
                Report("open the FS root", res);
                return;
            }

            if (HasHen()) {
                Report("start", Start());
            } else {
                Report("no HEN on the SD card", ResultSuccess());
            }
        }

    }

    void Initialize() {
        R_ABORT_UNLESS(os::CreateThread(std::addressof(g_thread), ThreadFunction, nullptr, g_thread_stack, sizeof(g_thread_stack), os::GetThreadPriority(os::GetCurrentThread())));
        os::StartThread(std::addressof(g_thread));
    }

}
#endif
