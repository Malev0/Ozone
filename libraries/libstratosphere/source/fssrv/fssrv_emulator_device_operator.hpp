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

namespace ams::fssrv::emu {

    /* [STOCK] The storage device type of the game card (command 800's argument). */
    constexpr inline u8 StorageDeviceType_SdCard   = 2;
    constexpr inline u8 StorageDeviceType_GameCard = 3;

    /* [S2] IStorageDeviceOperator. For the game card (type 3) the operator of the manager and  */
    /* that of the device take different operations. [NOT STOCK] No device of another type is   */
    /* emulated: its operations fail as unsupported. Unknown operations are logged.             */
    class StorageDeviceOperator {
        private:
            u8 m_type;
            bool m_is_device;
        public:
            StorageDeviceOperator(u8 type, bool is_device) : m_type(type), m_is_device(is_device) { /* ... */ }

            Result Operate(u32 op);
            Result OperateIn(const ams::sf::InNonSecureBuffer &in, s64 offset, s64 size, u32 op);
            Result OperateOut(ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, u32 op);
            Result OperateOut2(ams::sf::Out<s64> out_size1, const ams::sf::OutNonSecureBuffer &out1, ams::sf::Out<s64> out_size2, const ams::sf::OutNonSecureBuffer &out2, u32 op);
            Result OperateInOut(ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, const ams::sf::InNonSecureBuffer &in, s64 offset, s64 size, u32 op);
            Result OperateIn2Out(ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, const ams::sf::InNonSecureBuffer &in1, const ams::sf::InNonSecureBuffer &in2, s64 offset, s64 size, u32 op);
        private:
            bool IsGameCard() const { return m_type == StorageDeviceType_GameCard; }
            Result Unsupported(const char *name, u32 op);
    };
    static_assert(fssrv::sf::IsIStorageDeviceOperator<StorageDeviceOperator>);

    /* [STOCK] IStorageDevice. Only OpenOperator succeeds for a client; the rest return 0x313802. */
    class StorageDevice {
        private:
            u8 m_type;
        public:
            explicit StorageDevice(u8 type) : m_type(type) { /* ... */ }

            Result GetHandle(ams::sf::Out<u32> out);
            Result IsHandleValid(ams::sf::Out<bool> out);
            Result OpenOperator(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDeviceOperator>> out);
            Result Read(s64 offset, const ams::sf::OutNonSecureBuffer &buffer, s64 size);
            Result Write(s64 offset, const ams::sf::InNonSecureBuffer &buffer, s64 size);
            Result Flush();
            Result SetSize(s64 size);
            Result GetSize(ams::sf::Out<s64> out);
            Result OperateRange(ams::sf::Out<ams::fs::StorageQueryRangeInfo> out, s32 op_id, s64 offset, s64 size);
    };
    static_assert(fssrv::sf::IsIStorageDevice<StorageDevice>);

    /* [S2] IStorageDeviceManager for one storage device type. [NOT STOCK] Only the game card can */
    /* be inserted; a console also has devices of types 2 and 4. The stubbed commands fail as the */
    /* real FS's do.                                                                              */
    class StorageDeviceManager {
        private:
            u8 m_type;
        public:
            explicit StorageDeviceManager(u8 type) : m_type(type) { /* ... */ }

            Result IsInserted(ams::sf::Out<bool> out);
            Result IsHandleValid(ams::sf::Out<bool> out, u32 handle);
            Result OpenDetectionEvent(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out);
            Result OpenEventNotifier3(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out);
            Result OpenOperator(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDeviceOperator>> out);
            Result OpenDevice(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDevice>> out, u64 attribute);
            Result OpenStorage(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, u64 attribute);
            Result Invalidate();
    };
    static_assert(fssrv::sf::IsIStorageDeviceManager<StorageDeviceManager>);

    /* fsp-srv's IDeviceOperator for the emulator. The SD card is the host folder, so it is   */
    /* always inserted. Identifiers (CIDs, extended CSD, game card ID set) read as zero and  */
    /* error counters as empty. Every call is logged once, so the queries the firmware makes */
    /* are visible.                                                                          */
    /* [NOT STOCK] The game card commands (200-218) do not exist on a Switch 2, which closes */
    /* the session on them. They are left here and report no card; the card is reached       */
    /* through OpenStorageDeviceManager(3).                                                  */
    class DeviceOperator {
        public:
            Result IsSdCardInserted(ams::sf::Out<bool> out);
            Result GetSdCardSpeedMode(ams::sf::Out<s64> out);
            Result GetSdCardCid(ams::sf::OutBuffer out, s64 size);
            Result GetSdCardUserAreaSize(ams::sf::Out<s64> out);
            Result GetSdCardProtectedAreaSize(ams::sf::Out<s64> out);
            Result GetAndClearSdCardErrorInfo(ams::sf::Out<fs::StorageErrorInfo> out_sei, ams::sf::Out<s64> out_size, ams::sf::OutBuffer out_buf, s64 size);
            Result GetMmcCid(ams::sf::OutBuffer out, s64 size);
            Result GetMmcSpeedMode(ams::sf::Out<s64> out);
            Result GetMmcPatrolCount(ams::sf::Out<u32> out);
            Result GetAndClearMmcErrorInfo(ams::sf::Out<fs::StorageErrorInfo> out_sei, ams::sf::Out<s64> out_size, ams::sf::OutBuffer out_buf, s64 size);
            Result GetMmcExtendedCsd(ams::sf::OutBuffer out, s64 size);
            Result IsGameCardInserted(ams::sf::Out<bool> out);
            Result GetGameCardHandle(ams::sf::Out<u32> out);
            Result GetGameCardIdSet(ams::sf::OutBuffer out, s64 size);
            Result GetGameCardErrorReportInfo(ams::sf::Out<fs::GameCardErrorReportInfo> out);
            Result GetGameCardDeviceId(ams::sf::OutBuffer out, s64 size);
            Result SetSpeedEmulationMode(s32 mode);
            Result GetSpeedEmulationMode(ams::sf::Out<s32> out);
            Result SetApplicationStorageSpeed(s32 speed);
            Result SetGameCardClockRateForSpeedEmulation(s32 clock_rate);
            Result ClearGameCardClockRateForSpeedEmulation();
            Result ClearDeviceSimulationEvent(u32 type);
            Result OpenStorageDeviceManager(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDeviceManager>> out, u8 type);
    };
    static_assert(fssrv::sf::IsIDeviceOperator<DeviceOperator>);

}
