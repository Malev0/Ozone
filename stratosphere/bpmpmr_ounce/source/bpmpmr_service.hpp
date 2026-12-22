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
#include <stratosphere.hpp>

/* The Switch 2 clock/reset ("clkrst") and BPMP mailbox ("bpmpmr:*") services.                    */
/*                                                                                                */
/* On Switch 2 no dumped module hosts these; they come from a boot-package module we don't have.  */
/* Layouts are taken from the firmware's own clients (Bus) and SwitchBrew:                        */
/*   https://switchbrew.org/wiki/PCV_services            (IClkrstManager / IClkrstSession)        */
/*   https://switchbrew.org/wiki/Switch_2:_BPMP_services (bpmpmr:i)                               */
/* Bus's proxies for clkrst match the Switch 1 command table and argument layout. There is no     */
/* clock or reset hardware model behind this yet: state is kept per device code and every call    */
/* is logged.                                                                                     */

namespace ams::bpmpmr {

    struct ModuleState {
        u32 clock_rate;
        bool clock_enabled;
        bool power_enabled;
        bool reset_asserted;
        u8 reserved;
        u32 minimum_voltage_clock_rate;
    };
    static_assert(sizeof(ModuleState) == 0xC);

    struct ClkrstStateEntry {
        u32 device_code;
        u32 clock_rate;
        bool clock_enabled;
        bool power_enabled;
        bool reset_asserted;
        u8 reserved;
        u32 minimum_voltage_clock_rate;
    };
    static_assert(sizeof(ClkrstStateEntry) == 0x10);

}

#define AMS_BPMPMR_I_CLKRST_SESSION_INTERFACE_INFO(C, H)                                                                                                                                                 \
    AMS_SF_METHOD_INFO(C, H,  0, Result, EnableClock,                (),                                                                                                     ())                        \
    AMS_SF_METHOD_INFO(C, H,  1, Result, DisableClock,               (),                                                                                                     ())                        \
    AMS_SF_METHOD_INFO(C, H,  2, Result, AssertReset,                (),                                                                                                     ())                        \
    AMS_SF_METHOD_INFO(C, H,  3, Result, DeassertReset,              (),                                                                                                     ())                        \
    AMS_SF_METHOD_INFO(C, H,  4, Result, EnablePower,                (),                                                                                                     ())                        \
    AMS_SF_METHOD_INFO(C, H,  5, Result, DisablePower,               (),                                                                                                     ())                        \
    AMS_SF_METHOD_INFO(C, H,  6, Result, GetModuleState,             (ams::sf::Out<ams::bpmpmr::ModuleState> out),                                                           (out))                     \
    AMS_SF_METHOD_INFO(C, H,  7, Result, SetClockRate,               (u32 hz),                                                                                               (hz))                      \
    AMS_SF_METHOD_INFO(C, H,  8, Result, GetClockRate,               (ams::sf::Out<u32> out),                                                                                (out))                     \
    AMS_SF_METHOD_INFO(C, H,  9, Result, SetMinimumVoltageClockRate, (u32 hz),                                                                                               (hz))                      \
    AMS_SF_METHOD_INFO(C, H, 10, Result, GetPossibleClockRates,      (ams::sf::Out<s32> out_type, ams::sf::Out<s32> out_count, const ams::sf::OutAutoSelectArray<u32> &rates, s32 max_count), (out_type, out_count, rates, max_count)) \
    AMS_SF_METHOD_INFO(C, H, 11, Result, GetDvfsTable,               (ams::sf::Out<s32> out_count, const ams::sf::OutAutoSelectArray<u32> &rates, const ams::sf::OutAutoSelectArray<s32> &voltages, s32 max_count), (out_count, rates, voltages, max_count)) \
    AMS_SF_METHOD_INFO(C, H, 12, Result, IsParentClock,              (ams::sf::Out<bool> out, u32 device_code),                                                              (out, device_code))        \
    AMS_SF_METHOD_INFO(C, H, 13, Result, SetParentClock,             (u32 device_code),                                                                                      (device_code))             \
    AMS_SF_METHOD_INFO(C, H, 14, Result, Unknown14,                  (),                                                                                                     ())                        \
    AMS_SF_METHOD_INFO(C, H, 15, Result, Unknown15,                  (),                                                                                                     ())

AMS_SF_DEFINE_INTERFACE(ams::bpmpmr::impl, IClkrstSession, AMS_BPMPMR_I_CLKRST_SESSION_INTERFACE_INFO, 0x434C4B53)

#define AMS_BPMPMR_I_CLKRST_MANAGER_INTERFACE_INFO(C, H)                                                                                                                                                 \
    AMS_SF_METHOD_INFO(C, H,  0, Result, OpenSession,                    (ams::sf::Out<ams::sf::SharedPointer<ams::bpmpmr::impl::IClkrstSession>> out, u32 device_code, u32 unk), (out, device_code, unk)) \
    AMS_SF_METHOD_INFO(C, H,  1, Result, GetTemperatureThresholds,       (ams::sf::Out<s32> out_count, const ams::sf::OutMapAliasArray<u64> &thresholds, s32 max_count),     (out_count, thresholds, max_count)) \
    AMS_SF_METHOD_INFO(C, H,  2, Result, NotifyTemperature,              (float temperature),                                                                                (temperature))             \
    AMS_SF_METHOD_INFO(C, H,  3, Result, GetClkrstStateTable,            (ams::sf::Out<s32> out_count, const ams::sf::OutAutoSelectArray<ams::bpmpmr::ClkrstStateEntry> &table, s32 max_count), (out_count, table, max_count)) \
    AMS_SF_METHOD_INFO(C, H,  4, Result, GetClkrstStateTableUpdateEvent, (ams::sf::OutCopyHandle out),                                                                       (out))                     \
    AMS_SF_METHOD_INFO(C, H,  5, Result, GetClkrstStateTableCount,       (ams::sf::Out<s32> out),                                                                            (out))                     \
    AMS_SF_METHOD_INFO(C, H,  6, Result, PrintClockTree,                 (),                                                                                                 ())                        \
    AMS_SF_METHOD_INFO(C, H,  7, Result, Unknown7,                       (ams::sf::Out<u32> out),                                                                            (out))

AMS_SF_DEFINE_INTERFACE(ams::bpmpmr::impl, IClkrstManager, AMS_BPMPMR_I_CLKRST_MANAGER_INTERFACE_INFO, 0x434C4B4D)

/* bpmpmr:i: I2C transfers on buses only the BPMP can reach (device tree nintendo,driver = "bpmpmrq"). */
/* Bus sends an out auto-select buffer then an in pointer buffer, in that order.                     */
#define AMS_BPMPMR_I_I2C_INTERFACE_INFO(C, H)                                                                                                                                                            \
    AMS_SF_METHOD_INFO(C, H,  0, Result, ExecuteI2cCommands,             (const ams::sf::OutAutoSelectBuffer &out, const ams::sf::InPointerBuffer &commands),                (out, commands))

AMS_SF_DEFINE_INTERFACE(ams::bpmpmr::impl, II2cInterface, AMS_BPMPMR_I_I2C_INTERFACE_INFO, 0x42504D49)

/* bpmpmr:m (ptm.prod). Command 1 is called with (7, a per-rate table value or 0x585548, the rate  */
/* scaled down) when ptm changes a clock rate (it special-cases 3.2 GHz); the reply is only checked */
/* for success. The scaled rate is the memory bandwidth in kB/s: the memory clock               */
/* in kHz times 32 (68256000 for 2133 MHz), which the BPMP presumably turns into that clock.         */
#define AMS_BPMPMR_I_PTM_INTERFACE_INFO(C, H)                                                                                                                                                            \
    AMS_SF_METHOD_INFO(C, H,  1, Result, Unknown1,                       (u32 module, u32 value, u32 scaled_rate),                                                           (module, value, scaled_rate))

AMS_SF_DEFINE_INTERFACE(ams::bpmpmr::impl, IPtmInterface, AMS_BPMPMR_I_PTM_INTERFACE_INFO, 0x42504D4D)

/* bpmpmr:u (usb): no known layout. A placeholder id, so every real command is     */
/* logged by the CMIF dispatcher as unknown, with its id.                                            */
#define AMS_BPMPMR_I_UNKNOWN_INTERFACE_INFO(C, H)                                                                                                                                                        \
    AMS_SF_METHOD_INFO(C, H, 0x7FFF0000, Result, Placeholder,            (),                                                                                                 ())

AMS_SF_DEFINE_INTERFACE(ams::bpmpmr::impl, IUnknownInterface, AMS_BPMPMR_I_UNKNOWN_INTERFACE_INFO, 0x42504D55)

namespace ams::bpmpmr {

    void Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

    using ObjectFactory = sf::ObjectFactory<sf::ExpHeapAllocator::Policy>;
    sf::ExpHeapAllocator *GetObjectAllocator();

    class ClkrstSession {
        private:
            u32 m_device_code;
        public:
            explicit ClkrstSession(u32 device_code) : m_device_code(device_code) { /* ... */ }

            Result EnableClock();
            Result DisableClock();
            Result AssertReset();
            Result DeassertReset();
            Result EnablePower();
            Result DisablePower();
            Result GetModuleState(sf::Out<ModuleState> out);
            Result SetClockRate(u32 hz);
            Result GetClockRate(sf::Out<u32> out);
            Result SetMinimumVoltageClockRate(u32 hz);
            Result GetPossibleClockRates(sf::Out<s32> out_type, sf::Out<s32> out_count, const sf::OutAutoSelectArray<u32> &rates, s32 max_count);
            Result GetDvfsTable(sf::Out<s32> out_count, const sf::OutAutoSelectArray<u32> &rates, const sf::OutAutoSelectArray<s32> &voltages, s32 max_count);
            Result IsParentClock(sf::Out<bool> out, u32 device_code);
            Result SetParentClock(u32 device_code);
            Result Unknown14();
            Result Unknown15();
    };
    static_assert(impl::IsIClkrstSession<ClkrstSession>);

    class ClkrstManager {
        public:
            Result OpenSession(sf::Out<sf::SharedPointer<impl::IClkrstSession>> out, u32 device_code, u32 unk);
            Result GetTemperatureThresholds(sf::Out<s32> out_count, const sf::OutMapAliasArray<u64> &thresholds, s32 max_count);
            Result NotifyTemperature(float temperature);
            Result GetClkrstStateTable(sf::Out<s32> out_count, const sf::OutAutoSelectArray<ClkrstStateEntry> &table, s32 max_count);
            Result GetClkrstStateTableUpdateEvent(sf::OutCopyHandle out);
            Result GetClkrstStateTableCount(sf::Out<s32> out);
            Result PrintClockTree();
            Result Unknown7(sf::Out<u32> out);
    };
    static_assert(impl::IsIClkrstManager<ClkrstManager>);

    class I2cService {
        public:
            Result ExecuteI2cCommands(const sf::OutAutoSelectBuffer &out, const sf::InPointerBuffer &commands);
    };
    static_assert(impl::IsII2cInterface<I2cService>);

    class PtmService {
        public:
            Result Unknown1(u32 module, u32 value, u32 scaled_rate);
    };
    static_assert(impl::IsIPtmInterface<PtmService>);

    class UnknownService {
        private:
            const char *m_name;
        public:
            explicit UnknownService(const char *name) : m_name(name) { /* ... */ }
            Result Placeholder();
    };
    static_assert(impl::IsIUnknownInterface<UnknownService>);

    void InitializeClkrst();

    /* Registers with psc the power modules that nothing else registers here (bpmpmr_power_modules.cpp). */
    void StartPowerModules();

}
