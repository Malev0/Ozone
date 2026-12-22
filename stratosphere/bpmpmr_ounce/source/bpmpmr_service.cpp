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
            bool automatic_rate; /* Its last requested rate was ~0. */
        };

        constinit os::SdkMutex g_lock;
        constinit DeviceState g_devices[MaxDevices];
        constinit size_t g_device_count = 0;
        constinit os::SystemEventType g_state_table_event;
        constinit bool g_logged_temperature = false;

        /* GetPossibleClockRates returns only the minimum and maximum rates on Switch 2, as this type. */
        constexpr s32 ClockRateTypeRange = 2;

        /* The range for a device whose range is not known. */
        constexpr u32 MinimumClockRate = 32'768;
        constexpr u32 MaximumClockRate = 1'600'000'000;

        /* What a retail console reports for each device: the current rate and whether the clock is on      */
        /* (both taken here as the initial ones), and the possible range. A range of zero is a device that */
        /* has no rate to report. On the console, every device has power and is out of reset.              */
        struct DeviceInfo {
            u32 device_code;
            u32 clock_rate;
            u32 minimum_clock_rate;
            u32 maximum_clock_rate;
            bool clock_enabled;
        };

        constexpr const DeviceInfo DeviceInfos[] = {
            { 0x40000001, 1'100'800'000, 115'200'000, 1'702'400'000, true },
            { 0x40000002,   561'000'000, 306'000'000, 1'389'750'000, true },
            { 0x40000039, 2'133'000'000, 204'000'000, 3'750'000'000, false },
            { 0x40000401,    19'200'000,     150'000,    19'200'000, false },
            { 0x40000402,   750'000'000, 750'000'000,   750'000'000, true },
            { 0x40000403,   750'000'000, 750'000'000,   750'000'000, true },
            { 0x40000404,    81'600'000,   3'187'500,    81'600'000, true },
            { 0x40000405,   204'000'000, 204'000'000,   204'000'000, true },
            { 0x40000406,   300'000'000,   5'836'575,   375'000'000, true },
            { 0x40000407,    12'288'010,     384'000,    49'152'043, true },
            { 0x40000408,   204'000'000, 204'000'000,   204'000'000, false },
            { 0x4000040E,    19'200'000,  19'200'000,    19'200'000, false },
            { 0x4000040F,    12'288'010,     384'000,    12'288'010, false },
            { 0x40000411,    12'288'010,     384'000,    12'288'010, false },
            { 0x40000412,    12'288'010,     384'000,    12'288'010, false },
            { 0x40000413,    24'000'000,  24'000'000,    24'000'000, true },
            { 0x40000415,   750'000'000,   5'859'375,   750'000'000, true },
            { 0x40000416,    40'800'000,   3'187'500,    40'800'000, true },
            { 0x40000419,   204'000'000,   3'187'500,   204'000'000, false },
            { 0x4000041A,   204'000'000,  51'000'000,   204'000'000, false },
            { 0x4000041B,   204'000'000,   6'375'000,   408'000'000, false },
            { 0x4000041C,   750'000'000,  12'698'437,   999'998'437, true },
            { 0x4000041D,    49'152'043,     384'000,    49'152'043, false },
            { 0x4000041E,    49'152'043,     384'000,    49'152'043, false },
            { 0x40000424,    51'000'000,   3'187'500,    51'000'000, false },
            { 0x40000425,    12'000'000,   3'187'500,    51'000'000, true },
            { 0x40000426,    51'000'000,   3'187'500,    51'000'000, false },
            { 0x40000427,    51'000'000,   3'187'500,    51'000'000, false },
            { 0x40000428,    51'000'000,  51'000'000,    51'000'000, false },
            { 0x40000429,   561'000'000, 306'000'000, 1'389'750'000, true },
            { 0x4000042A,   204'000'000, 204'000'000,   204'000'000, true },
            { 0x4000042E,   204'000'000,   3'187'500,   408'000'000, false },
            { 0x4000042F,   120'000'000, 120'000'000,   120'000'000, false },
            { 0x40000438,    49'152'043,     384'000,    49'152'043, false },
            { 0x40000439,             0,           1, 1'705'032'704, false },
            { 0x4000043A,    49'152'043,     384'000,    49'152'043, false },
            { 0x4000043B,             0,           1, 1'705'032'704, false },
            { 0x4000043C,     1'536'001,     384'000,    49'152'043, true },
            { 0x4000043D,             0,           1, 1'705'032'704, false },
            { 0x4000043E,     1'536'001,     384'000,    49'152'043, true },
            { 0x4000043F,             0,           1, 1'705'032'704, false },
            { 0x40000440,    49'152'043,     384'000,    49'152'043, false },
            { 0x40000441,             0,           1, 1'705'032'704, false },
            { 0x40000442,    49'152'043,     384'000,    49'152'043, false },
            { 0x40000443,             0,           1, 1'705'032'704, false },
            { 0x40000445,             0,           0,             0, true },
            { 0x40000447,   272'000'000,  25'500'000,   272'000'000, false },
            { 0x40000448,   102'000'000, 102'000'000,   102'000'000, true },
            { 0x40000449,   208'333'333,   4'882'812,   625'000'000, true },
            { 0x4000044A,   583'680'000,           1,   583'680'000, true },
            { 0x4000044B,    12'019'230,  12'019'230,    12'019'230, true },
            { 0x4000044C,       300'480,     300'480,       300'480, true },
            { 0x4000044D,    26'041'666,  26'041'666,    26'041'666, true },
            { 0x4000044E,       217'013,     217'013,       217'013, true },
            { 0x4000044F,   583'680'000,           1,   583'680'000, true },

            /* From the state table, which has no ranges: these are placeholders. */
            { 0x400004A7, 0x1C3A9000, MinimumClockRate, MaximumClockRate, true },
            { 0x40000532, 0x29F63000, MinimumClockRate, MaximumClockRate, false },
            { 0x400005DE, 0x286F9000, MinimumClockRate, MaximumClockRate, true },
        };

        constexpr const DeviceInfo *FindDeviceInfo(u32 device_code) {
            for (const auto &info : DeviceInfos) {
                if (info.device_code == device_code) {
                    return std::addressof(info);
                }
            }
            return nullptr;
        }

        /* Within these ranges, exactly the devices in the table exist. Other codes have not been checked. */
        constexpr bool IsCheckedDeviceCode(u32 device_code) {
            return (0x40000001 <= device_code && device_code <= 0x4000005F) ||
                   (device_code == 0x40000080) ||
                   (0x400000C9 <= device_code && device_code <= 0x400000CD) ||
                   (0x40000400 <= device_code && device_code <= 0x4000044F);
        }

        /* The devices in the manager's state table, in order. */
        constexpr const u32 StateTableDeviceCodes[] = { 0x40000001, 0x40000002, 0x40000039, 0x400005DE, 0x40000532, 0x400004A7, };

        /* Results without a known name. */
        constexpr u32 ResultValueNoClockRate          = 0x501; /* 2257-0002 */
        constexpr u32 ResultValueNoDvfsTable          = 0x2C5; /* 2197-0001 */

        ModuleState &GetState(u32 device_code) {
            std::scoped_lock lk(g_lock);
            for (size_t i = 0; i < g_device_count; ++i) {
                if (g_devices[i].device_code == device_code) {
                    return g_devices[i].state;
                }
            }
            AMS_ABORT_UNLESS(g_device_count < MaxDevices);
            const auto *info = FindDeviceInfo(device_code);
            auto &dev = g_devices[g_device_count++];
            dev.device_code = device_code;
            dev.state = {
                .clock_rate = info != nullptr ? info->clock_rate : 0,
                .clock_enabled = info != nullptr && info->clock_enabled,
                .power_enabled = true,
                .reset_asserted = false,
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

        /* 0 if the port is not mapped. The caller holds g_lock. */
        uintptr_t GetResetPort() {
            static constinit uintptr_t s_port = 0;
            if (s_port == 0) {
                s_port = dd::QueryIoMapping(ResetPortPhysicalAddress, 0x1000);
            }
            return s_port;
        }

        void NotifyResetPort(u32 device_code, ResetPortOp op) {
            std::scoped_lock lk(g_lock);
            if (const uintptr_t port = GetResetPort(); port != 0) {
                *reinterpret_cast<volatile u32 *>(port + 0x0) = device_code;
                *reinterpret_cast<volatile u32 *>(port + 0x4) = op;
            }
        }

        /* The memory (EMC) clock. Its rate is in Switch 1 terms, half the data rate per pin: the */
        /* retail range ends at 3750 MHz, LPDDR5X-7500. No conversion is needed for the cap.    */
        constexpr u32 EmcDeviceCode           = 0x40000039;
        constexpr u32 ResetPortDramMaxMhz     = 0x8;
        constexpr u32 DefaultDramMaxClockRate = 3'750'000'000;

        /* The chosen DRAM's rated maximum, which the emulator reports through the port. */
        u32 GetDramMaximumClockRate() {
            std::scoped_lock lk(g_lock);
            const uintptr_t port = GetResetPort();
            const u32 mhz = port != 0 ? *reinterpret_cast<volatile u32 *>(port + ResetPortDramMaxMhz) : 0;
            return mhz != 0 ? mhz * 1'000'000u : DefaultDramMaxClockRate;
        }

        /* The memory clock ptm last asked the BPMP for (bpmpmr:m): 2133 MHz handheld, 3200 MHz docked. */
        constinit u32 g_memory_clock_rate = 2'133'000'000;
        constexpr u32 DockedMemoryClockRate = 3'200'000'000;

        /* ptm sets the devices of the state table to ~0, and a console then reports the rates of the */
        /* performance mode for them, not the maximum. The handheld ones are in the table above. The  */
        /* docked ones are the CPU, GPU and memory rates of performance configuration 0x30001.        */
        /* [NOT STOCK] The boost modes, and the other three devices when docked, are not known.        */
        u32 GetAutomaticClockRate(u32 device_code, const DeviceInfo &info) {
            const bool docked = g_memory_clock_rate >= DockedMemoryClockRate;
            switch (device_code) {
                case 0x40000001:    return docked ? 998'400'000   : info.clock_rate;
                case 0x40000002:    return docked ? 1'007'250'000 : info.clock_rate;
                case EmcDeviceCode: return std::min(g_memory_clock_rate, GetDramMaximumClockRate());
                default:            return info.clock_rate;
            }
        }

        /* The audio clocks divide 49.152043 MHz by a whole number, up to 128. */
        constexpr u32 AudioParentClockRate = 49'152'043;

        u32 RoundClockRate(u32 device_code, u32 hz) {
            const auto *info = FindDeviceInfo(device_code);
            if (info == nullptr || info->maximum_clock_rate == 0) {
                return std::clamp(hz, MinimumClockRate, MaximumClockRate);
            }
            if (hz == std::numeric_limits<u32>::max()) {
                return GetAutomaticClockRate(device_code, *info);
            }

            /* [NOT STOCK] A memory rate asked for by value may go above the retail maximum, up to the */
            /* rating of the DRAM chosen in the emulator.                                              */
            const u32 maximum = device_code == EmcDeviceCode ? GetDramMaximumClockRate() : info->maximum_clock_rate;
            const u32 rate    = std::clamp(hz, info->minimum_clock_rate, maximum);
            if (info->maximum_clock_rate == AudioParentClockRate) {
                return AudioParentClockRate / std::clamp<u32>((AudioParentClockRate + rate / 2) / rate, 1, 128);
            }

            /* The hardware picks the nearest rate its dividers allow; only the range is known here. */
            return rate;
        }

        void SetAutomaticRate(u32 device_code, bool automatic) {
            static_cast<void>(GetState(device_code));
            std::scoped_lock lk(g_lock);
            for (size_t i = 0; i < g_device_count; ++i) {
                if (g_devices[i].device_code == device_code) {
                    g_devices[i].automatic_rate = automatic;
                }
            }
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
        const u32 rate = RoundClockRate(m_device_code, hz);
        SetAutomaticRate(m_device_code, hz == std::numeric_limits<u32>::max());
        if (m_device_code == EmcDeviceCode) {
            Log("[clkrst] %08x clock rate set to %u\n", m_device_code, rate);
        }
        GetState(m_device_code).clock_rate = rate;
        SignalStateChanged();
        R_SUCCEED();
    }

    Result ClkrstSession::GetClockRate(sf::Out<u32> out) {
        const auto *info = FindDeviceInfo(m_device_code);
        R_UNLESS(info == nullptr || info->maximum_clock_rate != 0, result::impl::MakeResult(ResultValueNoClockRate));

        out.SetValue(GetState(m_device_code).clock_rate);
        R_SUCCEED();
    }

    Result ClkrstSession::SetMinimumVoltageClockRate(u32 hz) {
        Log("[clkrst] %08x SetMinimumVoltageClockRate(%u)\n", m_device_code, hz);
        GetState(m_device_code).minimum_voltage_clock_rate = m_device_code == EmcDeviceCode ? std::min(hz, GetDramMaximumClockRate()) : hz;
        R_SUCCEED();
    }

    Result ClkrstSession::GetPossibleClockRates(sf::Out<s32> out_type, sf::Out<s32> out_count, const sf::OutAutoSelectArray<u32> &rates, s32 max_count) {
        Log("[clkrst] %08x GetPossibleClockRates(max %d)\n", m_device_code, max_count);
        const auto *info = FindDeviceInfo(m_device_code);
        R_UNLESS(info == nullptr || info->maximum_clock_rate != 0, result::impl::MakeResult(ResultValueNoClockRate));

        s32 count = 0;
        if (max_count > 0 && rates.GetSize() > 0) { rates[count++] = info != nullptr ? info->minimum_clock_rate : MinimumClockRate; }
        u32 maximum = info != nullptr ? info->maximum_clock_rate : MaximumClockRate;
        if (m_device_code == EmcDeviceCode) {
            maximum = std::min(maximum, GetDramMaximumClockRate());
        }
        if (max_count > 1 && rates.GetSize() > 1) { rates[count++] = maximum; }
        out_type.SetValue(ClockRateTypeRange);
        out_count.SetValue(count);
        R_SUCCEED();
    }

    Result ClkrstSession::GetDvfsTable(sf::Out<s32> out_count, const sf::OutAutoSelectArray<u32> &rates, const sf::OutAutoSelectArray<s32> &voltages, s32 max_count) {
        /* No device has a DVFS table on a retail console. */
        AMS_UNUSED(out_count, rates, voltages);
        Log("[clkrst] %08x GetDvfsTable(max %d)\n", m_device_code, max_count);
        R_THROW(result::impl::MakeResult(ResultValueNoDvfsTable));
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
        if (IsCheckedDeviceCode(device_code) && FindDeviceInfo(device_code) == nullptr) {
            Log("[clkrst] OpenSession(%08x, %u): no such device\n", device_code, unk);
            R_THROW(ddsf::ResultDeviceCodeNotFound());
        }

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

    Result ClkrstManager::GetClkrstStateTable(sf::Out<s32> out_count, const sf::OutAutoSelectArray<ClkrstStateEntry> &table, s32 max_count) {
        const size_t count = std::min<size_t>({ util::size(StateTableDeviceCodes), static_cast<size_t>(std::max(max_count, 0)), table.GetSize() });
        for (size_t i = 0; i < count; ++i) {
            const auto &s = GetState(StateTableDeviceCodes[i]);
            table[i] = { StateTableDeviceCodes[i], s.clock_rate, s.clock_enabled, s.power_enabled, s.reset_asserted, 0, s.minimum_voltage_clock_rate };
        }
        out_count.SetValue(static_cast<s32>(count));
        R_SUCCEED();
    }

    Result ClkrstManager::GetClkrstStateTableUpdateEvent(sf::OutCopyHandle out) {
        out.SetValue(os::GetReadableHandleOfSystemEvent(std::addressof(g_state_table_event)), false);
        R_SUCCEED();
    }

    Result ClkrstManager::GetClkrstStateTableCount(sf::Out<s32> out) {
        out.SetValue(static_cast<s32>(util::size(StateTableDeviceCodes)));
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

        /* The memory clock in kHz times 32. */
        {
            std::scoped_lock lk(g_lock);
            g_memory_clock_rate = static_cast<u32>(std::min<u64>(static_cast<u64>(scaled_rate) / 32 * 1000, std::numeric_limits<u32>::max()));
        }

        /* The devices set to ~0 follow the performance mode. */
        for (const u32 device_code : StateTableDeviceCodes) {
            const auto *info = FindDeviceInfo(device_code);
            bool automatic = false;
            {
                std::scoped_lock lk(g_lock);
                for (size_t i = 0; i < g_device_count; ++i) {
                    automatic |= g_devices[i].device_code == device_code && g_devices[i].automatic_rate;
                }
            }
            if (automatic) {
                GetState(device_code).clock_rate = GetAutomaticClockRate(device_code, *info);
            }
        }
        SignalStateChanged();
        R_SUCCEED();
    }

    Result UnknownService::Placeholder() {
        Log("[%s] placeholder\n", m_name);
        R_SUCCEED();
    }

}
