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
#include <stratosphere/fssrv/fssrv_emulator_content_source.hpp>
#include "fssrv_emulator_device_operator.hpp"
#include "fssrv_emulator_game_card.hpp"
#include "impl/fssrv_allocator_for_service_framework.hpp"

namespace ams::fssrv::emu {

    namespace {

        /* Sizes reported for the emulated SD card: a 64 GiB card with no protected area. */
        constexpr s64 SdCardUserAreaSize      = 64_GB;
        constexpr s64 SdCardProtectedAreaSize = 0;

        /* Logs the first call of each kind. */
        void LogCall(const char *name, bool *logged) {
            if (!*logged) {
                *logged = true;
                char buf[0x80];
                const int len = util::TSNPrintf(buf, sizeof(buf), "[fs] DeviceOperator::%s\n", name);
                static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
            }
        }

        #define FS_DEVOP_LOG(name) do { static constinit bool s_logged = false; LogCall(name, std::addressof(s_logged)); } while (0)

        void ZeroBuffer(ams::sf::OutBuffer &out, s64 size) {
            std::memset(out.GetPointer(), 0, std::min<size_t>(out.GetSize(), static_cast<size_t>(std::max<s64>(size, 0))));
        }

    }

    namespace {

        /* [STOCK] Operation numbers of the 23.0.1 ns client (functions 0x1a0cb0 to 0x1a56d0). */
        /* The names are guesses, ours.                                                         */
        enum GameCardManagerOperation : u32 {
            GameCardManagerOperation_GetHandle       = 2,
            GameCardManagerOperation_Prepare         = 4,
            GameCardManagerOperation_IsNewCardFormat = 0x80,
            GameCardManagerOperation_GetOptionalData = 0x87,
        };

        enum SdCardManagerOperation : u32 {
            SdCardManagerOperation_IsSdExpress = 19, /* ns calls the value "IsSdExpress" in its reports. */
        };

        enum GameCardDeviceOperation : u32 {
            GameCardDeviceOperation_GetDeviceId    = 3,
            GameCardDeviceOperation_GetCertificate = 5,
            GameCardDeviceOperation_GetProperties  = 7,
            GameCardDeviceOperation_GetHeaderArea  = 8,
            GameCardDeviceOperation_SetLaunchFlag  = 0x85, /* Our name. */
        };

    }

    Result StorageDeviceOperator::Unsupported(const char *name, u32 op) {
        /* [NOT STOCK] Logging, once for each operation number below 0x100 of a kind of operator. */
        static constinit u64 s_logged[2][4] = {};
        bool log = true;
        if (op < 0x100) {
            u64 &word = s_logged[m_is_device][op / 64];
            const u64 bit = UINT64_C(1) << (op % 64);
            log = (word & bit) == 0;
            word |= bit;
        }
        if (log) {
            char buf[0x80];
            const int len = util::TSNPrintf(buf, sizeof(buf), "[fs] StorageDevice%sOperator(type %u)::%s(op %u) -> unsupported\n", m_is_device ? "" : "Manager", m_type, name, op);
            static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
        }
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDeviceOperator::Operate(u32 op) {
        /* [NOT STOCK] ns does this before asking whether a card is in (0x1a0cb0). What the console */
        /* does for it is unknown; there is nothing to do here.                                     */
        R_SUCCEED_IF(this->IsGameCard() && !m_is_device && op == GameCardManagerOperation_Prepare);
        R_RETURN(this->Unsupported("Operate", op));
    }

    Result StorageDeviceOperator::OperateIn(const ams::sf::InNonSecureBuffer &in, s64 offset, s64 size, u32 op) {
        AMS_UNUSED(in, offset, size);

        /* [NOT STOCK] ns sets a one-byte flag (1) on the card's device just before it starts the card's game, and */
        /* gives up on the game if that fails. What it changes in the device is unknown; a host file has no such state. */
        R_SUCCEED_IF(this->IsGameCard() && m_is_device && op == GameCardDeviceOperation_SetLaunchFlag);

        R_RETURN(this->Unsupported("OperateIn", op));
    }

    Result StorageDeviceOperator::OperateOut(ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, u32 op) {
        /* [STOCK] A byte. ns rejects a card that is not a microSD Express one (0x1edf3c), so the folder is one. */
        if (m_type == StorageDeviceType_SdCard && !m_is_device && op == SdCardManagerOperation_IsSdExpress) {
            R_UNLESS(out.GetSize() >= 1, fs::ResultInvalidSize());
            out.GetPointer()[0] = 1;
            out_size.SetValue(1);
            R_SUCCEED();
        }

        R_UNLESS(this->IsGameCard(), this->Unsupported("OperateOut", op));

        u8 * const dst = out.GetPointer();
        const size_t dst_size = out.GetSize();
        size_t size = 0;

        if (m_is_device) {
            switch (op) {
                case GameCardDeviceOperation_GetDeviceId:    R_TRY(ReadGameCardDeviceId(dst, dst_size, std::addressof(size)));    break;
                case GameCardDeviceOperation_GetCertificate: R_TRY(ReadGameCardCertificate(dst, dst_size, std::addressof(size))); break;
                case GameCardDeviceOperation_GetProperties:  R_TRY(ReadGameCardProperties(dst, dst_size, std::addressof(size)));  break;
                case GameCardDeviceOperation_GetHeaderArea:  R_TRY(ReadGameCardHeaderArea(dst, dst_size, std::addressof(size)));  break;
                default: R_RETURN(this->Unsupported("OperateOut", op));
            }
        } else {
            switch (op) {
                case GameCardManagerOperation_GetHandle: {
                    /* [STOCK] A 4-byte handle. */
                    u32 handle;
                    R_TRY(GetGameCardSlotHandle(std::addressof(handle)));
                    R_UNLESS(dst_size >= sizeof(handle), fs::ResultInvalidSize());
                    std::memcpy(dst, std::addressof(handle), sizeof(handle));
                    size = sizeof(handle);
                    break;
                }
                case GameCardManagerOperation_IsNewCardFormat:
                    /* [STOCK] A byte, zero for a card whose header follows a signature (ns 0x1a32c0 */
                    /* takes the package id from 0x110 of operation 8 for zero, 0x10 otherwise).     */
                    /* [NOT STOCK] Only that format is supported, so it is always zero.              */
                    R_UNLESS(IsGameCardSlotInserted(), fs::ResultGameCardNotInserted());
                    R_UNLESS(dst_size >= 1, fs::ResultInvalidSize());
                    dst[0] = 0;
                    size = 1;
                    break;
                case GameCardManagerOperation_GetOptionalData:
                    /* [NOT STOCK] Guess: ns (0x1a56d0) takes a size of zero as "none" and goes on. */
                    /* What the data is on a console is unknown.                                     */
                    R_UNLESS(IsGameCardSlotInserted(), fs::ResultGameCardNotInserted());
                    size = 0;
                    break;
                default:
                    R_RETURN(this->Unsupported("OperateOut", op));
            }
        }

        out_size.SetValue(size);
        R_SUCCEED();
    }

    Result StorageDeviceOperator::OperateOut2(ams::sf::Out<s64> out_size1, const ams::sf::OutNonSecureBuffer &out1, ams::sf::Out<s64> out_size2, const ams::sf::OutNonSecureBuffer &out2, u32 op) {
        AMS_UNUSED(out_size1, out1, out_size2, out2);
        R_RETURN(this->Unsupported("OperateOut2", op));
    }

    Result StorageDeviceOperator::OperateInOut(ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, const ams::sf::InNonSecureBuffer &in, s64 offset, s64 size, u32 op) {
        AMS_UNUSED(out_size, out, in, offset, size);
        R_RETURN(this->Unsupported("OperateInOut", op));
    }

    Result StorageDeviceOperator::OperateIn2Out(ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, const ams::sf::InNonSecureBuffer &in1, const ams::sf::InNonSecureBuffer &in2, s64 offset, s64 size, u32 op) {
        AMS_UNUSED(out_size, out, in1, in2, offset, size);
        R_RETURN(this->Unsupported("OperateIn2Out", op));
    }

    Result StorageDeviceManager::OpenOperator(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDeviceOperator>> out) {
        auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IStorageDeviceOperator, StorageDeviceOperator>(m_type, false);
        R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        out.SetValue(std::move(object));
        R_SUCCEED();
    }

    Result StorageDeviceManager::IsInserted(ams::sf::Out<bool> out) {
        /* [STOCK] Whether the card is in. */
        if (m_type == StorageDeviceType_GameCard) {
            *out = IsGameCardSlotInserted();
            R_SUCCEED();
        }

        /* The SD card is in when there is a host folder for it. */
        if (m_type == StorageDeviceType_SdCard) {
            auto *source = GetContentSource();
            std::shared_ptr<fs::fsa::IFileSystem> sd_card;
            *out = source != nullptr && R_SUCCEEDED(source->OpenSdCardFileSystem(std::addressof(sd_card)));
            R_SUCCEED();
        }

        /* [NOT STOCK] No device of another type is emulated. */
        char buf[0x60];
        const int len = util::TSNPrintf(buf, sizeof(buf), "[fs] StorageDeviceManager(type %u)::IsInserted -> false\n", m_type);
        static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
        *out = false;
        R_SUCCEED();
    }

    Result StorageDeviceManager::IsHandleValid(ams::sf::Out<bool> out, u32 handle) {
        /* [STOCK] The handle of the inserted card, until it is removed or changes mode. */
        R_UNLESS(m_type == StorageDeviceType_GameCard, fs::ResultUnsupportedOperation());
        *out = IsGameCardSlotHandleValid(handle);
        R_SUCCEED();
    }

    Result StorageDeviceManager::OpenDetectionEvent(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out) {
        AMS_UNUSED(out);
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDeviceManager::OpenEventNotifier3(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out) {
        AMS_UNUSED(out);
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDeviceManager::OpenDevice(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDevice>> out, u64 attribute) {
        /* [STOCK] The card's device, which clients use for its operator (ns passes attribute 0). */
        if (m_type == StorageDeviceType_GameCard) {
            auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IStorageDevice, StorageDevice>(m_type);
            R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
            out.SetValue(std::move(object));
            R_SUCCEED();
        }

        /* [NOT STOCK] No device of another type is emulated, so the open fails. */
        char buf[0x70];
        const int len = util::TSNPrintf(buf, sizeof(buf), "[fs] StorageDeviceManager(type %u)::OpenDevice(%lx) -> unsupported\n", m_type, attribute);
        static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDeviceManager::OpenStorage(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, u64 attribute) {
        AMS_UNUSED(out, attribute);
        R_THROW(fs::ResultUnsupportedOperation());
    }

    /* [STOCK] A client of the device itself gets 0x313802 from all but OpenOperator. */
    Result StorageDevice::GetHandle(ams::sf::Out<u32> out) {
        AMS_UNUSED(out);
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDevice::IsHandleValid(ams::sf::Out<bool> out) {
        AMS_UNUSED(out);
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDevice::OpenOperator(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDeviceOperator>> out) {
        auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IStorageDeviceOperator, StorageDeviceOperator>(m_type, true);
        R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        out.SetValue(std::move(object));
        R_SUCCEED();
    }

    Result StorageDevice::Read(s64 offset, const ams::sf::OutNonSecureBuffer &buffer, s64 size) {
        AMS_UNUSED(offset, buffer, size);
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDevice::Write(s64 offset, const ams::sf::InNonSecureBuffer &buffer, s64 size) {
        AMS_UNUSED(offset, buffer, size);
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDevice::Flush() {
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDevice::SetSize(s64 size) {
        AMS_UNUSED(size);
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDevice::GetSize(ams::sf::Out<s64> out) {
        AMS_UNUSED(out);
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDevice::OperateRange(ams::sf::Out<ams::fs::StorageQueryRangeInfo> out, s32 op_id, s64 offset, s64 size) {
        AMS_UNUSED(out, op_id, offset, size);
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDeviceManager::Invalidate() {
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result DeviceOperator::IsSdCardInserted(ams::sf::Out<bool> out) {
        FS_DEVOP_LOG("IsSdCardInserted");
        *out = true;
        R_SUCCEED();
    }

    Result DeviceOperator::GetSdCardSpeedMode(ams::sf::Out<s64> out) {
        FS_DEVOP_LOG("GetSdCardSpeedMode");
        *out = fs::SdCardSpeedMode_Sdr104;
        R_SUCCEED();
    }

    Result DeviceOperator::GetSdCardCid(ams::sf::OutBuffer out, s64 size) {
        FS_DEVOP_LOG("GetSdCardCid");
        ZeroBuffer(out, size);
        R_SUCCEED();
    }

    Result DeviceOperator::GetSdCardUserAreaSize(ams::sf::Out<s64> out) {
        FS_DEVOP_LOG("GetSdCardUserAreaSize");
        *out = SdCardUserAreaSize;
        R_SUCCEED();
    }

    Result DeviceOperator::GetSdCardProtectedAreaSize(ams::sf::Out<s64> out) {
        FS_DEVOP_LOG("GetSdCardProtectedAreaSize");
        *out = SdCardProtectedAreaSize;
        R_SUCCEED();
    }

    Result DeviceOperator::GetAndClearSdCardErrorInfo(ams::sf::Out<fs::StorageErrorInfo> out_sei, ams::sf::Out<s64> out_size, ams::sf::OutBuffer out_buf, s64 size) {
        FS_DEVOP_LOG("GetAndClearSdCardErrorInfo");
        *out_sei  = {};
        *out_size = 0;
        ZeroBuffer(out_buf, size);
        R_SUCCEED();
    }

    Result DeviceOperator::GetMmcCid(ams::sf::OutBuffer out, s64 size) {
        FS_DEVOP_LOG("GetMmcCid");
        ZeroBuffer(out, size);
        R_SUCCEED();
    }

    Result DeviceOperator::GetMmcSpeedMode(ams::sf::Out<s64> out) {
        FS_DEVOP_LOG("GetMmcSpeedMode");
        *out = fs::MmcSpeedMode_Hs400;
        R_SUCCEED();
    }

    Result DeviceOperator::GetMmcPatrolCount(ams::sf::Out<u32> out) {
        FS_DEVOP_LOG("GetMmcPatrolCount");
        *out = 0;
        R_SUCCEED();
    }

    Result DeviceOperator::GetAndClearMmcErrorInfo(ams::sf::Out<fs::StorageErrorInfo> out_sei, ams::sf::Out<s64> out_size, ams::sf::OutBuffer out_buf, s64 size) {
        FS_DEVOP_LOG("GetAndClearMmcErrorInfo");
        *out_sei  = {};
        *out_size = 0;
        ZeroBuffer(out_buf, size);
        R_SUCCEED();
    }

    Result DeviceOperator::GetMmcExtendedCsd(ams::sf::OutBuffer out, s64 size) {
        FS_DEVOP_LOG("GetMmcExtendedCsd");
        ZeroBuffer(out, size);
        R_SUCCEED();
    }

    Result DeviceOperator::IsGameCardInserted(ams::sf::Out<bool> out) {
        FS_DEVOP_LOG("IsGameCardInserted");
        *out = false;
        R_SUCCEED();
    }

    Result DeviceOperator::GetGameCardHandle(ams::sf::Out<u32> out) {
        /* No card: the handle query fails as a card access failure. */
        FS_DEVOP_LOG("GetGameCardHandle");
        AMS_UNUSED(out);
        R_THROW(fs::ResultGameCardAccessFailed());
    }

    Result DeviceOperator::GetGameCardIdSet(ams::sf::OutBuffer out, s64 size) {
        FS_DEVOP_LOG("GetGameCardIdSet");
        ZeroBuffer(out, size);
        R_SUCCEED();
    }

    Result DeviceOperator::GetGameCardErrorReportInfo(ams::sf::Out<fs::GameCardErrorReportInfo> out) {
        FS_DEVOP_LOG("GetGameCardErrorReportInfo");
        *out = {};
        R_SUCCEED();
    }

    Result DeviceOperator::GetGameCardDeviceId(ams::sf::OutBuffer out, s64 size) {
        FS_DEVOP_LOG("GetGameCardDeviceId");
        ZeroBuffer(out, size);
        R_SUCCEED();
    }

    /* [NOT STOCK] Storage speed settings only slow real devices down. They are accepted and ignored here. */
    Result DeviceOperator::SetSpeedEmulationMode(s32 mode) {
        AMS_UNUSED(mode);
        R_SUCCEED();
    }

    Result DeviceOperator::GetSpeedEmulationMode(ams::sf::Out<s32> out) {
        *out = 0;
        R_SUCCEED();
    }

    Result DeviceOperator::SetApplicationStorageSpeed(s32 speed) {
        AMS_UNUSED(speed);
        R_SUCCEED();
    }

    Result DeviceOperator::SetGameCardClockRateForSpeedEmulation(s32 clock_rate) {
        AMS_UNUSED(clock_rate);
        R_SUCCEED();
    }

    Result DeviceOperator::ClearGameCardClockRateForSpeedEmulation() {
        R_SUCCEED();
    }

    Result DeviceOperator::ClearDeviceSimulationEvent(u32 type) {
        AMS_UNUSED(type);
        R_SUCCEED();
    }

    Result DeviceOperator::OpenStorageDeviceManager(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDeviceManager>> out, u8 type) {
        FS_DEVOP_LOG("OpenStorageDeviceManager");
        auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IStorageDeviceManager, StorageDeviceManager>(type);
        R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        out.SetValue(std::move(object));
        R_SUCCEED();
    }

}
