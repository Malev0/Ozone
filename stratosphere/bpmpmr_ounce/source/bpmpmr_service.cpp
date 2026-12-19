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
            dev.state = { .clock_rate = 0, .clock_enabled = false, .power_enabled = false, .reset_asserted = true, .reserved = 0, .minimum_voltage_clock_rate = 0 };
            return dev.state;
        }

        void SignalStateChanged() {
            os::SignalSystemEvent(std::addressof(g_state_table_event));
        }

    }

    void InitializeClkrst() {
        R_ABORT_UNLESS(os::CreateSystemEvent(std::addressof(g_state_table_event), os::EventClearMode_AutoClear, true));
    }

    /* IClkrstSession. */
    Result ClkrstSession::EnableClock()   { Log("[clkrst] %08x EnableClock\n", m_device_code);   GetState(m_device_code).clock_enabled  = true;  SignalStateChanged(); R_SUCCEED(); }
    Result ClkrstSession::DisableClock()  { Log("[clkrst] %08x DisableClock\n", m_device_code);  GetState(m_device_code).clock_enabled  = false; SignalStateChanged(); R_SUCCEED(); }
    Result ClkrstSession::AssertReset()   { Log("[clkrst] %08x AssertReset\n", m_device_code);   GetState(m_device_code).reset_asserted = true;  SignalStateChanged(); R_SUCCEED(); }
    Result ClkrstSession::DeassertReset() { Log("[clkrst] %08x DeassertReset\n", m_device_code); GetState(m_device_code).reset_asserted = false; SignalStateChanged(); R_SUCCEED(); }
    Result ClkrstSession::EnablePower()   { Log("[clkrst] %08x EnablePower\n", m_device_code);   GetState(m_device_code).power_enabled  = true;  SignalStateChanged(); R_SUCCEED(); }
    Result ClkrstSession::DisablePower()  { Log("[clkrst] %08x DisablePower\n", m_device_code);  GetState(m_device_code).power_enabled  = false; SignalStateChanged(); R_SUCCEED(); }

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
        Log("[clkrst] OpenSession(%08x, %u)\n", device_code, unk);
        static_cast<void>(GetState(device_code));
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

    /* bpmpmr:i. Each command is [u8 address][u8 dir (0 write, 1 read)][u8 len][u8 data[len] for writes]. */
    /* No device behind it yet: writes are logged, reads return zeros, packed in order into the output.   */
    Result I2cService::ExecuteI2cCommands(const sf::OutAutoSelectBuffer &out, const sf::InPointerBuffer &commands) {
        const u8 *cmd = commands.GetPointer();
        const size_t cmd_size = commands.GetSize();
        u8 *dst = out.GetPointer();
        const size_t dst_size = out.GetSize();
        size_t out_pos = 0;

        char line[0xC0];
        int len = util::TSNPrintf(line, sizeof(line), "[bpmpmr:i] %zu bytes in, %zu out:", cmd_size, dst_size);
        for (size_t i = 0; i < cmd_size && len < static_cast<int>(sizeof(line)) - 4; ++i) {
            len += util::TSNPrintf(line + len, sizeof(line) - len, " %02x", cmd[i]);
        }
        Log("%s\n", line);

        size_t pos = 0;
        while (pos + 3 <= cmd_size) {
            const u8 dir = cmd[pos + 1];
            const u8 n   = cmd[pos + 2];
            pos += 3;
            if (dir == 0) {
                pos += n;
            } else {
                /* Reads carry their length in the third byte or, per SwitchBrew, 0: then read one byte. */
                const size_t read_len = n != 0 ? n : 1;
                for (size_t i = 0; i < read_len && out_pos < dst_size; ++i) {
                    dst[out_pos++] = 0;
                }
            }
        }
        if (out_pos < dst_size) {
            std::memset(dst + out_pos, 0, dst_size - out_pos);
        }
        R_SUCCEED();
    }

    Result UnknownService::Placeholder() {
        Log("[%s] placeholder\n", m_name);
        R_SUCCEED();
    }

}
