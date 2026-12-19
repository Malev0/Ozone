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

    /* [S2] IStorageDeviceOperator for a storage device type with no device behind it: every */
    /* operation fails as unsupported, and the operation IDs are logged.                     */
    class StorageDeviceOperator {
        private:
            u8 m_type;
        public:
            explicit StorageDeviceOperator(u8 type) : m_type(type) { /* ... */ }

            Result Operate(u32 op);
            Result OperateIn(const ams::sf::InNonSecureBuffer &in, s64 offset, s64 size, u32 op);
            Result OperateOut(ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, u32 op);
            Result OperateOut2(ams::sf::Out<s64> out_size1, const ams::sf::OutNonSecureBuffer &out1, ams::sf::Out<s64> out_size2, const ams::sf::OutNonSecureBuffer &out2, u32 op);
            Result OperateInOut(ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, const ams::sf::InNonSecureBuffer &in, s64 offset, s64 size, u32 op);
            Result OperateIn2Out(ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, const ams::sf::InNonSecureBuffer &in1, const ams::sf::InNonSecureBuffer &in2, s64 offset, s64 size, u32 op);
        private:
            Result Unsupported(const char *name, u32 op);
    };
    static_assert(fssrv::sf::IsIStorageDeviceOperator<StorageDeviceOperator>);

    /* [S2] IStorageDeviceManager for one storage device type. No device of any type is  */
    /* reported as inserted yet; the stubbed commands fail as the real FS's do.          */
    class StorageDeviceManager {
        private:
            u8 m_type;
        public:
            explicit StorageDeviceManager(u8 type) : m_type(type) { /* ... */ }

            Result IsInserted(ams::sf::Out<bool> out);
            Result OpenDetectionEvent(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out);
            Result OpenEventNotifier3(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out);
            Result OpenOperator(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDeviceOperator>> out);
            Result OpenDevice(u64 id);
            Result OpenStorage(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out);
            Result Invalidate();
    };
    static_assert(fssrv::sf::IsIStorageDeviceManager<StorageDeviceManager>);

    /* fsp-srv's IDeviceOperator for the emulator. The SD card is the host folder, so it is   */
    /* always inserted; there is no game card. Identifiers (CIDs, extended CSD, game card ID */
    /* set) read as zero and error counters as empty. Every call is logged once, so the      */
    /* queries the firmware makes are visible.                                               */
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
            Result OpenStorageDeviceManager(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDeviceManager>> out, u8 type);
    };
    static_assert(fssrv::sf::IsIDeviceOperator<DeviceOperator>);

}
