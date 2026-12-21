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
#if defined(AMS_OUNCE_BOOT_VIRTUAL_INPUT)
#include <stratosphere.hpp>
#include <switch/services/hiddbg.h>

/* The emulator has no Joy-Con 2 rail yet. This attaches two virtual controllers through hid:dbg, */
/* and copies the host's keyboard and pointer state to them from QEMU's t239-virtual-input device.  */
namespace ams::boot::virtual_input {

    namespace {

        /* See hw/arm/tegra2/t239_virtual_input in the emulator. */
        constexpr dd::PhysicalAddress DeviceAddress = 0x1FFF0000;
        constexpr u32 DeviceMagic = 0x31444150; /* "PAD1" */
        constexpr s32 TouchScale  = 0x7FFF;

        /* The coordinates that hid reports for the touch panel. */
        constexpr s32 TouchWidth  = 1280;
        constexpr s32 TouchHeight = 720;

        struct HostState {
            u32 magic;
            s32 touch_count;    /* 0 or 1. */
            u32 buttons[2];     /* Left, right. */
            s32 stick[2][2];    /* Left x and y, right x and y. */
            s32 touch[2];
        };
        static_assert(sizeof(HostState) == 0x28);

        alignas(os::MemoryPageSize) constinit u8 g_work_buffer[0x4000];

        void Report(const char *stage, Result result) {
            char line[0x60];
            const int length = util::TSNPrintf(line, sizeof(line), "[virtual input] %s: 0x%x\n", stage, result.GetValue());
            static_cast<void>(svc::OutputDebugString(line, std::min<size_t>(length, sizeof(line) - 1)));
        }

        bool ReadHostState(HostState *out, uintptr_t registers) {
            u32 words[sizeof(HostState) / sizeof(u32)];
            for (size_t i = 0; i < util::size(words); ++i) {
                words[i] = reg::Read(registers + i * sizeof(u32));
            }
            std::memcpy(out, words, sizeof(*out));
            return out->magic == DeviceMagic;
        }

        Result Attach(HiddbgHdlsHandle (&handles)[2]) {
            /* The Hdls structures changed in 9.0.0, 12.0.0 and 13.0.0. */
            ::hosversionSet(MAKEHOSVERSION(23, 0, 1));
            R_TRY(::hiddbgInitialize());

            HiddbgHdlsSessionId session = {};
            R_TRY(::hiddbgAttachHdlsWorkBuffer(std::addressof(session), g_work_buffer, sizeof(g_work_buffer)));

            HiddbgHdlsDeviceInfo info = {};
            info.npadInterfaceType  = HidNpadInterfaceType_Rail;
            info.singleColorButtons = 0x101010FF;

            info.deviceType      = HidDeviceType_JoyLeft2;
            info.singleColorBody = 0x42BDEAFF;
            R_TRY(::hiddbgAttachHdlsVirtualDevice(std::addressof(handles[0]), std::addressof(info)));

            info.deviceType      = HidDeviceType_JoyRight1;
            info.singleColorBody = 0xF58328FF;
            R_RETURN(::hiddbgAttachHdlsVirtualDevice(std::addressof(handles[1]), std::addressof(info)));
        }

        Result SetPad(HiddbgHdlsHandle handle, const HostState &host_state, int side) {
            HiddbgHdlsState state = {};
            state.battery_level = 4;
            state.flags         = 1;
            state.buttons       = host_state.buttons[side];

            auto &stick = (side == 0) ? state.analog_stick_l : state.analog_stick_r;
            stick.x = host_state.stick[side][0];
            stick.y = host_state.stick[side][1];

            R_RETURN(::hiddbgSetHdlsState(handle, std::addressof(state)));
        }

        Result SetTouch(const HostState &host_state) {
            if (host_state.touch_count == 0) {
                R_RETURN(::hiddbgUnsetTouchScreenAutoPilotState());
            }

            HidTouchState touch = {};
            touch.x          = host_state.touch[0] * TouchWidth  / (TouchScale + 1);
            touch.y          = host_state.touch[1] * TouchHeight / (TouchScale + 1);
            touch.diameter_x = 15;
            touch.diameter_y = 15;
            R_RETURN(::hiddbgSetTouchScreenAutoPilotState(std::addressof(touch), 1));
        }

    }

    void Loop() {
        HiddbgHdlsHandle handles[2] = {};
        const Result attach_result = Attach(handles);
        Report("attach", attach_result);
        if (R_FAILED(attach_result)) {
            return;
        }

        const uintptr_t registers = dd::QueryIoMapping(DeviceAddress, os::MemoryPageSize);

        HostState last = {};
        Report("left", SetPad(handles[0], last, 0));
        Report("right", SetPad(handles[1], last, 1));

        while (true) {
            if (HostState state; registers != 0 && ReadHostState(std::addressof(state), registers)) {
                for (int side = 0; side < 2; ++side) {
                    if (state.buttons[side] != last.buttons[side] || std::memcmp(state.stick[side], last.stick[side], sizeof(state.stick[side])) != 0) {
                        Report(side == 0 ? "left" : "right", SetPad(handles[side], state, side));
                    }
                }
                if (state.touch_count != last.touch_count || std::memcmp(state.touch, last.touch, sizeof(state.touch)) != 0) {
                    Report("touch", SetTouch(state));
                }
                last = state;
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(16));
        }
    }

}
#endif
