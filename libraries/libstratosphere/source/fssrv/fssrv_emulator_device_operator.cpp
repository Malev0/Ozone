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
#include "fssrv_emulator_device_operator.hpp"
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

    Result StorageDeviceOperator::Unsupported(const char *name, u32 op) {
        char buf[0x80];
        const int len = util::TSNPrintf(buf, sizeof(buf), "[fs] StorageDeviceOperator(type %u)::%s(op %u) -> unsupported\n", m_type, name, op);
        static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDeviceOperator::Operate(u32 op) {
        R_RETURN(this->Unsupported("Operate", op));
    }

    Result StorageDeviceOperator::OperateIn(const ams::sf::InNonSecureBuffer &in, s64 offset, s64 size, u32 op) {
        AMS_UNUSED(in, offset, size);
        R_RETURN(this->Unsupported("OperateIn", op));
    }

    Result StorageDeviceOperator::OperateOut(ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, u32 op) {
        AMS_UNUSED(out_size, out);
        R_RETURN(this->Unsupported("OperateOut", op));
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
        auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IStorageDeviceOperator, StorageDeviceOperator>(m_type);
        R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        out.SetValue(std::move(object));
        R_SUCCEED();
    }

    Result StorageDeviceManager::IsInserted(ams::sf::Out<bool> out) {
        char buf[0x60];
        const int len = util::TSNPrintf(buf, sizeof(buf), "[fs] StorageDeviceManager(type %u)::IsInserted -> false\n", m_type);
        static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
        *out = false;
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

    Result StorageDeviceManager::OpenDevice(u64 id) {
        /* Returns an IStorageDevice on the console. No device is emulated, so the open fails */
        /* (the request's output object is not declared until a device exists to return).    */
        char buf[0x70];
        const int len = util::TSNPrintf(buf, sizeof(buf), "[fs] StorageDeviceManager(type %u)::OpenDevice(%lx) -> unsupported\n", m_type, id);
        static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
        R_THROW(fs::ResultUnsupportedOperation());
    }

    Result StorageDeviceManager::OpenStorage(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out) {
        AMS_UNUSED(out);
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

    Result DeviceOperator::OpenStorageDeviceManager(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDeviceManager>> out, u8 type) {
        FS_DEVOP_LOG("OpenStorageDeviceManager");
        auto object = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IStorageDeviceManager, StorageDeviceManager>(type);
        R_UNLESS(object != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        out.SetValue(std::move(object));
        R_SUCCEED();
    }

}
