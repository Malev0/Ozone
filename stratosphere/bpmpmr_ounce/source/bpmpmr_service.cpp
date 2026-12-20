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

namespace ams::bpmpmr {

    namespace {

        /* Software clock/reset state, one entry per device code a client has opened. */
        constexpr size_t MaxDevices = 128;

        struct DeviceState {
            u32 device_code;
            ModuleState state;
            bool opened;
        };

        constinit os::SdkMutex g_lock;
        constinit DeviceState g_devices[MaxDevices];
        constinit size_t g_device_count = 0;
        constinit os::SystemEventType g_state_table_event;
        constinit bool g_logged_temperature = false;

        /* Without a clock tree model, report the same range for every clock. SwitchBrew notes that   */
        /* on Switch 2 GetPossibleClockRates returns only the minimum and maximum rates.              */
        constexpr u32 MinimumClockRate = 32'768;
        constexpr u32 MaximumClockRate = 1'600'000'000;
        constexpr s32 ClockRateTypeRange = 1;

        /* nvservices reads this GPU clock to configure the FECS watchdog.
         * Use a provisional boot rate until the GPU clock tree is modelled. */
        constexpr u32 GpuClockDeviceCode = 0x40000429;
        constexpr u32 GpuBootClockRate = 300'000'000;

        ModuleState &GetState(u32 device_code) {
            std::scoped_lock lk(g_lock);
            for (size_t i = 0; i < g_device_count; ++i) {
                if (g_devices[i].device_code == device_code) {
                    return g_devices[i].state;
                }
            }
            AMS_ABORT_UNLESS(g_device_count < MaxDevices);
            auto &dev = g_devices[g_device_count++];
            dev.device_code = device_code;
            dev.state = {
                .clock_rate = device_code == GpuClockDeviceCode ? GpuBootClockRate : 0,
                .clock_enabled = false,
                .power_enabled = false,
                .reset_asserted = true,
                .reserved = 0,
                .minimum_voltage_clock_rate = 0,
            };
            return dev.state;
        }

        /* True the first time a session is opened for the device. */
        bool MarkOpened(u32 device_code) {
            static_cast<void>(GetState(device_code));
            std::scoped_lock lk(g_lock);
            for (size_t i = 0; i < g_device_count; ++i) {
                if (g_devices[i].device_code == device_code) {
                    const bool first = !g_devices[i].opened;
                    g_devices[i].opened = true;
                    return first;
                }
            }
            return false;
        }

        void SignalStateChanged() {
            os::SignalSystemEvent(std::addressof(g_state_table_event));
        }

        /*
         * The emulator's clock and reset port: on hardware the BPMP applies
         * these changes to the clock and reset controller; here device models
         * that need them (the ADSP's reset) watch this paravirtual port.
         */
        constexpr dd::PhysicalAddress ResetPortPhysicalAddress = 0x12010000;
        enum ResetPortOp : u32 {
            ResetPortOp_AssertReset   = 1,
            ResetPortOp_DeassertReset = 2,
            ResetPortOp_EnableClock   = 3,
            ResetPortOp_DisableClock  = 4,
            ResetPortOp_EnablePower   = 5,
            ResetPortOp_DisablePower  = 6,
        };

        void NotifyResetPort(u32 device_code, ResetPortOp op) {
            static constinit uintptr_t s_port = 0;
            std::scoped_lock lk(g_lock);
            if (s_port == 0) {
                s_port = dd::QueryIoMapping(ResetPortPhysicalAddress, 0x1000);
                if (s_port == 0) {
                    return;
                }
            }
            *reinterpret_cast<volatile u32 *>(s_port + 0x0) = device_code;
            *reinterpret_cast<volatile u32 *>(s_port + 0x4) = op;
        }

    }

    void InitializeClkrst() {
        R_ABORT_UNLESS(os::CreateSystemEvent(std::addressof(g_state_table_event), os::EventClearMode_AutoClear, true));
    }

    /* IClkrstSession. */
    Result ClkrstSession::EnableClock()   { Log("[clkrst] %08x EnableClock\n", m_device_code);   GetState(m_device_code).clock_enabled  = true;  SignalStateChanged(); NotifyResetPort(m_device_code, ResetPortOp_EnableClock); R_SUCCEED(); }
    Result ClkrstSession::DisableClock()  { Log("[clkrst] %08x DisableClock\n", m_device_code);  GetState(m_device_code).clock_enabled  = false; SignalStateChanged(); NotifyResetPort(m_device_code, ResetPortOp_DisableClock); R_SUCCEED(); }
    Result ClkrstSession::AssertReset()   { Log("[clkrst] %08x AssertReset\n", m_device_code);   GetState(m_device_code).reset_asserted = true;  SignalStateChanged(); NotifyResetPort(m_device_code, ResetPortOp_AssertReset); R_SUCCEED(); }
    Result ClkrstSession::DeassertReset() { Log("[clkrst] %08x DeassertReset\n", m_device_code); GetState(m_device_code).reset_asserted = false; SignalStateChanged(); NotifyResetPort(m_device_code, ResetPortOp_DeassertReset); R_SUCCEED(); }
    Result ClkrstSession::EnablePower()   { Log("[clkrst] %08x EnablePower\n", m_device_code);   GetState(m_device_code).power_enabled  = true;  SignalStateChanged(); NotifyResetPort(m_device_code, ResetPortOp_EnablePower); R_SUCCEED(); }
    Result ClkrstSession::DisablePower()  { Log("[clkrst] %08x DisablePower\n", m_device_code);  GetState(m_device_code).power_enabled  = false; SignalStateChanged(); NotifyResetPort(m_device_code, ResetPortOp_DisablePower); R_SUCCEED(); }

    Result ClkrstSession::GetModuleState(sf::Out<ModuleState> out) {
        out.SetValue(GetState(m_device_code));
        R_SUCCEED();
    }

    Result ClkrstSession::SetClockRate(u32 hz) {
        Log("[clkrst] %08x SetClockRate(%u)\n", m_device_code, hz);
        GetState(m_device_code).clock_rate = std::clamp(hz, MinimumClockRate, MaximumClockRate);
        SignalStateChanged();
        R_SUCCEED();
    }

    Result ClkrstSession::GetClockRate(sf::Out<u32> out) {
        out.SetValue(GetState(m_device_code).clock_rate);
        R_SUCCEED();
    }

    Result ClkrstSession::SetMinimumVoltageClockRate(u32 hz) {
        Log("[clkrst] %08x SetMinimumVoltageClockRate(%u)\n", m_device_code, hz);
        GetState(m_device_code).minimum_voltage_clock_rate = hz;
        R_SUCCEED();
    }

    Result ClkrstSession::GetPossibleClockRates(sf::Out<s32> out_type, sf::Out<s32> out_count, const sf::OutMapAliasArray<u32> &rates, s32 max_count) {
        Log("[clkrst] %08x GetPossibleClockRates(max %d)\n", m_device_code, max_count);
        s32 count = 0;
        if (max_count > 0 && rates.GetSize() > 0) { rates[count++] = MinimumClockRate; }
        if (max_count > 1 && rates.GetSize() > 1) { rates[count++] = MaximumClockRate; }
        out_type.SetValue(ClockRateTypeRange);
        out_count.SetValue(count);
        R_SUCCEED();
    }

    Result ClkrstSession::GetDvfsTable(sf::Out<s32> out_count, const sf::OutAutoSelectArray<u32> &rates, const sf::OutAutoSelectArray<s32> &voltages, s32 max_count) {
        AMS_UNUSED(rates, voltages);
        Log("[clkrst] %08x GetDvfsTable(max %d)\n", m_device_code, max_count);
        out_count.SetValue(0);
        R_SUCCEED();
    }

    Result ClkrstSession::IsParentClock(sf::Out<bool> out, u32 device_code) {
        Log("[clkrst] %08x IsParentClock(%08x)\n", m_device_code, device_code);
        out.SetValue(false);
        R_SUCCEED();
    }

    Result ClkrstSession::SetParentClock(u32 device_code) {
        Log("[clkrst] %08x SetParentClock(%08x)\n", m_device_code, device_code);
        R_SUCCEED();
    }

    Result ClkrstSession::Unknown14() { Log("[clkrst] %08x command 14\n", m_device_code); R_SUCCEED(); }
    Result ClkrstSession::Unknown15() { Log("[clkrst] %08x command 15\n", m_device_code); R_SUCCEED(); }

    /* IClkrstManager. */
    Result ClkrstManager::OpenSession(sf::Out<sf::SharedPointer<impl::IClkrstSession>> out, u32 device_code, u32 unk) {
        /* Bus reopens a session for every PWM access, so only the first open of a device is logged. */
        if (MarkOpened(device_code)) {
            Log("[clkrst] OpenSession(%08x, %u)\n", device_code, unk);
        }
        auto session = ObjectFactory::CreateSharedEmplaced<impl::IClkrstSession, ClkrstSession>(GetObjectAllocator(), device_code);
        AMS_ABORT_UNLESS(session != nullptr);
        *out = std::move(session);
        R_SUCCEED();
    }

    Result ClkrstManager::GetTemperatureThresholds(sf::Out<s32> out_count, const sf::OutMapAliasArray<u64> &thresholds, s32 max_count) {
        AMS_UNUSED(thresholds);
        Log("[clkrst] GetTemperatureThresholds(max %d)\n", max_count);
        out_count.SetValue(0);
        R_SUCCEED();
    }

    Result ClkrstManager::NotifyTemperature(float temperature) {
        if (!g_logged_temperature) {
            g_logged_temperature = true;
            Log("[clkrst] NotifyTemperature(%d mC) (logged once)\n", static_cast<int>(temperature * 1000.0f));
        }
        R_SUCCEED();
    }

    Result ClkrstManager::GetClkrstStateTable(sf::Out<s32> out_count, const sf::OutMapAliasArray<ClkrstStateEntry> &table, s32 max_count) {
        std::scoped_lock lk(g_lock);
        const size_t count = std::min<size_t>({ g_device_count, static_cast<size_t>(std::max(max_count, 0)), table.GetSize() });
        for (size_t i = 0; i < count; ++i) {
            const auto &s = g_devices[i].state;
            table[i] = { g_devices[i].device_code, s.clock_rate, (s.clock_enabled ? 1u : 0u) | (s.power_enabled ? 2u : 0u) | (s.reset_asserted ? 4u : 0u), s.minimum_voltage_clock_rate };
        }
        out_count.SetValue(static_cast<s32>(count));
        R_SUCCEED();
    }

    Result ClkrstManager::GetClkrstStateTableUpdateEvent(sf::OutCopyHandle out) {
        out.SetValue(os::GetReadableHandleOfSystemEvent(std::addressof(g_state_table_event)), false);
        R_SUCCEED();
    }

    Result ClkrstManager::GetClkrstStateTableCount(sf::Out<s32> out) {
        std::scoped_lock lk(g_lock);
        out.SetValue(static_cast<s32>(g_device_count));
        R_SUCCEED();
    }

    Result ClkrstManager::PrintClockTree() {
        std::scoped_lock lk(g_lock);
        Log("[clkrst] PrintClockTree: %zu devices\n", g_device_count);
        for (size_t i = 0; i < g_device_count; ++i) {
            const auto &s = g_devices[i].state;
            Log("[clkrst]   %08x rate %u clk %d pwr %d rst %d\n", g_devices[i].device_code, s.clock_rate, s.clock_enabled, s.power_enabled, s.reset_asserted);
        }
        R_SUCCEED();
    }

    Result ClkrstManager::Unknown7(sf::Out<u32> out) {
        Log("[clkrst] manager command 7\n");
        out.SetValue(0);
        R_SUCCEED();
    }

    namespace {

        /* The BPMP-owned I2C controller (device tree i2c@31a0000, nintendo,driver = "bpmpmrq"). On the */
        /* console the BPMP firmware drives it on bpmpmr's behalf; here bpmpmr drives it directly, in   */
        /* the Tegra packet mode, polled.                                                               */
        constexpr dd::PhysicalAddress BpmpI2cPhysicalAddress = 0x031a0000;
        constexpr size_t BpmpI2cSize = 0x1000;

        constexpr u32 RegCnfg                 = 0x000;
        constexpr u32 RegTxPacketFifo         = 0x050;
        constexpr u32 RegRxFifo               = 0x054;
        constexpr u32 RegPacketTransferStatus = 0x058;
        constexpr u32 RegInterruptStatus      = 0x068;
        constexpr u32 RegMstFifoControl       = 0x0b4;

        constexpr u32 CnfgPacketModeEnable = (1u << 10);
        constexpr u32 CnfgNewMasterFsm     = (1u << 11);
        constexpr u32 PacketTransferComplete = (1u << 24);
        constexpr u32 InterruptNoAck            = (1u << 3);
        constexpr u32 InterruptArbitrationLost  = (1u << 2);
        constexpr u32 HeaderProtocolI2c = (1u << 4);
        constexpr u32 HeaderRead        = (1u << 19);
        constexpr u32 HeaderRepeatStart = (1u << 16);

        constinit uintptr_t g_i2c_base = 0;
        constinit os::SdkMutex g_i2c_mutex;
        constinit u32 g_packet_id = 0;

        ALWAYS_INLINE u32 ReadReg(u32 offset) { return *reinterpret_cast<volatile u32 *>(g_i2c_base + offset); }
        ALWAYS_INLINE void WriteReg(u32 offset, u32 value) { *reinterpret_cast<volatile u32 *>(g_i2c_base + offset) = value; }

        bool EnsureController() {
            if (g_i2c_base == 0) {
                g_i2c_base = dd::QueryIoMapping(BpmpI2cPhysicalAddress, BpmpI2cSize);
                if (g_i2c_base == 0) {
                    Log("[bpmpmr:i] the BPMP I2C controller is not mapped\n");
                    return false;
                }
                WriteReg(RegCnfg, CnfgPacketModeEnable | CnfgNewMasterFsm);
                WriteReg(RegMstFifoControl, 3);
                WriteReg(RegInterruptStatus, 0xFFFFFFFF);
            }
            return true;
        }

        /* One packet: a write of data[0..len) or a read into data[0..len). */
        Result Transfer(u8 address, bool read, bool repeat_start, u8 *data, size_t len) {
            WriteReg(RegInterruptStatus, 0xFFFFFFFF);
            const u32 packet_id = (g_packet_id++) & 0xFF;
            WriteReg(RegTxPacketFifo, (packet_id << 16) | HeaderProtocolI2c);
            WriteReg(RegTxPacketFifo, static_cast<u32>(len - 1) & 0xFFF);
            WriteReg(RegTxPacketFifo, (static_cast<u32>(address) << 1) | (read ? HeaderRead : 0) | (repeat_start ? HeaderRepeatStart : 0));
            if (!read) {
                for (size_t i = 0; i < len; i += 4) {
                    u32 word = 0;
                    for (size_t j = 0; j < 4 && i + j < len; ++j) {
                        word |= static_cast<u32>(data[i + j]) << (8 * j);
                    }
                    WriteReg(RegTxPacketFifo, word);
                }
            }

            /* Wait for completion or an error. */
            for (int i = 0; i < 10000; ++i) {
                const u32 status = ReadReg(RegInterruptStatus);
                R_UNLESS((status & InterruptNoAck) == 0,           i2c::ResultNoAck());
                R_UNLESS((status & InterruptArbitrationLost) == 0, i2c::ResultBusBusy());
                if (ReadReg(RegPacketTransferStatus) & PacketTransferComplete) {
                    break;
                }
                os::SleepThread(TimeSpan::FromMicroSeconds(10));
            }

            if (read) {
                for (size_t i = 0; i < len; i += 4) {
                    const u32 word = ReadReg(RegRxFifo);
                    for (size_t j = 0; j < 4 && i + j < len; ++j) {
                        data[i + j] = static_cast<u8>(word >> (8 * j));
                    }
                }
            }
            R_SUCCEED();
        }

    }

    /* bpmpmr:i command 0. The input is a batch of commands, each [u8 address][u8 dir (0 write,   */
    /* 1 read)][u8 len][u8 data[len] for writes]; read data is packed in order into the output.    */
    /* A write followed by a read of the same device is one transaction with a repeated start      */
    /* (a register read).                                                                          */
    Result I2cService::ExecuteI2cCommands(const sf::OutAutoSelectBuffer &out, const sf::InPointerBuffer &commands) {
        const u8 *cmd = commands.GetPointer();
        const size_t cmd_size = commands.GetSize();
        u8 *dst = out.GetPointer();
        const size_t dst_size = out.GetSize();
        size_t out_pos = 0;
        std::memset(dst, 0, dst_size);

        std::scoped_lock lk(g_i2c_mutex);
        R_UNLESS(EnsureController(), i2c::ResultBusBusy());

        Result result = ResultSuccess();
        size_t pos = 0;
        while (pos + 3 <= cmd_size && R_SUCCEEDED(result)) {
            const u8 address = cmd[pos + 0];
            const u8 dir     = cmd[pos + 1];
            const u8 n       = cmd[pos + 2];
            pos += 3;
            if (dir == 0) {
                if (pos + n > cmd_size || n == 0) {
                    break;
                }
                u8 data[0x100];
                std::memcpy(data, cmd + pos, n);
                pos += n;
                const bool next_is_read = pos + 3 <= cmd_size && cmd[pos] == address && cmd[pos + 1] == 1;
                result = Transfer(address, false, next_is_read, data, n);
            } else {
                const size_t read_len = std::min<size_t>(n != 0 ? n : 1, dst_size - out_pos);
                if (read_len == 0) {
                    break;
                }
                result = Transfer(address, true, false, dst + out_pos, read_len);
                out_pos += read_len;
            }
        }

        char line[0xC0];
        int len = util::TSNPrintf(line, sizeof(line), "[bpmpmr:i] %08x:", result.GetValue());
        for (size_t i = 0; i < cmd_size && len < static_cast<int>(sizeof(line)) - 4; ++i) {
            len += util::TSNPrintf(line + len, sizeof(line) - len, " %02x", cmd[i]);
        }
        if (out_pos > 0) {
            len += util::TSNPrintf(line + len, sizeof(line) - len, " ->");
            for (size_t i = 0; i < out_pos && len < static_cast<int>(sizeof(line)) - 4; ++i) {
                len += util::TSNPrintf(line + len, sizeof(line) - len, " %02x", dst[i]);
            }
        }
        /* Bus polls some PMIC registers continuously: log a transaction only when it differs */
        /* from the previous one, and count the identical repeats in between.               */
        static constinit char s_last_line[sizeof(line)] = {};
        static constinit u32 s_repeats = 0;
        if (std::strcmp(line, s_last_line) == 0) {
            ++s_repeats;
        } else {
            if (s_repeats > 0) {
                Log("[bpmpmr:i] (previous transaction repeated %u times)\n", s_repeats);
                s_repeats = 0;
            }
            std::memcpy(s_last_line, line, sizeof(line));
            Log("%s\n", line);
        }
        R_RETURN(result);
    }

    Result PtmService::Unknown1(u32 module, u32 value, u32 scaled_rate) {
        Log("[bpmpmr:m] Unknown1(module %u, value 0x%08x, scaled rate %u)\n", module, value, scaled_rate);
        R_SUCCEED();
    }

    Result UnknownService::Placeholder() {
        Log("[%s] placeholder\n", m_name);
        R_SUCCEED();
    }

}
