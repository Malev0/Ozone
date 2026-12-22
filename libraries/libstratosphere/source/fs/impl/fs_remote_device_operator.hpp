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

namespace ams::fs::impl {

    #if defined(ATMOSPHERE_OS_HORIZON)
    /* [STOCK] The Switch 2 storage device manager's wire format, as the 23.0.1 clients use it. */
    /* Only what our own clients (ncm) need is here; the rest reports UnsupportedOperation.    */
    class RemoteStorageDeviceOperator {
        private:
            ::Service m_service;
        public:
            RemoteStorageDeviceOperator(::Service &s) : m_service(s) { /* ... */ }

            virtual ~RemoteStorageDeviceOperator() {
                serviceClose(std::addressof(m_service));
            }
        public:
            Result Operate(u32 op) {
                R_RETURN(serviceDispatchIn(std::addressof(m_service), 0, op));
            }

            Result OperateOut(ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, u32 op) {
                R_RETURN(serviceDispatchInOut(std::addressof(m_service), 10, op, *out_size.GetPointer(),
                    .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out | SfBufferAttr_HipcMapTransferAllowsNonSecure },
                    .buffers      = { { out.GetPointer(), out.GetSize() } },
                ));
            }

            Result OperateIn(const ams::sf::InNonSecureBuffer &, s64, s64, u32) { R_THROW(fs::ResultUnsupportedOperation()); }
            Result OperateOut2(ams::sf::Out<s64>, const ams::sf::OutNonSecureBuffer &, ams::sf::Out<s64>, const ams::sf::OutNonSecureBuffer &, u32) { R_THROW(fs::ResultUnsupportedOperation()); }
            Result OperateInOut(ams::sf::Out<s64>, const ams::sf::OutNonSecureBuffer &, const ams::sf::InNonSecureBuffer &, s64, s64, u32) { R_THROW(fs::ResultUnsupportedOperation()); }
            Result OperateIn2Out(ams::sf::Out<s64>, const ams::sf::OutNonSecureBuffer &, const ams::sf::InNonSecureBuffer &, const ams::sf::InNonSecureBuffer &, s64, s64, u32) { R_THROW(fs::ResultUnsupportedOperation()); }
    };
    static_assert(fssrv::sf::IsIStorageDeviceOperator<RemoteStorageDeviceOperator>);

    class RemoteStorageDeviceManager {
        private:
            ::Service m_service;
        public:
            RemoteStorageDeviceManager(::Service &s) : m_service(s) { /* ... */ }

            virtual ~RemoteStorageDeviceManager() {
                serviceClose(std::addressof(m_service));
            }
        public:
            Result IsInserted(ams::sf::Out<bool> out) {
                u8 v = 0;
                R_TRY(serviceDispatchOut(std::addressof(m_service), 0, v));
                out.SetValue(v & 1);
                R_SUCCEED();
            }

            Result IsHandleValid(ams::sf::Out<bool> out, u32 handle) {
                u8 v = 0;
                R_TRY(serviceDispatchInOut(std::addressof(m_service), 1, handle, v));
                out.SetValue(v & 1);
                R_SUCCEED();
            }

            Result OpenOperator(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDeviceOperator>> out) {
                ::Service s;
                R_TRY(serviceDispatch(std::addressof(m_service), 10,
                    .out_num_objects = 1,
                    .out_objects     = std::addressof(s),
                ));
                out.SetValue(ams::sf::CreateSharedObjectEmplaced<fssrv::sf::IStorageDeviceOperator, RemoteStorageDeviceOperator>(s));
                R_SUCCEED();
            }

            Result OpenDetectionEvent(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>>) { R_THROW(fs::ResultUnsupportedOperation()); }
            Result OpenEventNotifier3(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>>) { R_THROW(fs::ResultUnsupportedOperation()); }
            Result OpenDevice(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDevice>>, u64) { R_THROW(fs::ResultUnsupportedOperation()); }
            Result OpenStorage(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>>, u64) { R_THROW(fs::ResultUnsupportedOperation()); }
            Result Invalidate() { R_THROW(fs::ResultUnsupportedOperation()); }
    };
    static_assert(fssrv::sf::IsIStorageDeviceManager<RemoteStorageDeviceManager>);

    class RemoteDeviceOperator {
        private:
            ::FsDeviceOperator m_operator;
        public:
            RemoteDeviceOperator(::FsDeviceOperator &o) : m_operator(o) { /* ... */ }

            virtual ~RemoteDeviceOperator() {
                fsDeviceOperatorClose(std::addressof(m_operator));
            }
        public:
            Result IsSdCardInserted(ams::sf::Out<bool> out) {
                R_RETURN(fsDeviceOperatorIsSdCardInserted(std::addressof(m_operator), out.GetPointer()));
            }

            Result GetSdCardSpeedMode(ams::sf::Out<s64> out) {
                R_RETURN(fsDeviceOperatorGetSdCardSpeedMode(std::addressof(m_operator), out.GetPointer()));
            }

            Result GetSdCardCid(ams::sf::OutBuffer out, s64 size) {
                R_RETURN(fsDeviceOperatorGetSdCardCid(std::addressof(m_operator), out.GetPointer(), out.GetSize(), size));
            }

            Result GetSdCardUserAreaSize(ams::sf::Out<s64> out) {
                R_RETURN(fsDeviceOperatorGetSdCardUserAreaSize(std::addressof(m_operator), out.GetPointer()));
            }

            Result GetSdCardProtectedAreaSize(ams::sf::Out<s64> out) {
                R_RETURN(fsDeviceOperatorGetSdCardProtectedAreaSize(std::addressof(m_operator), out.GetPointer()));
            }

            Result GetAndClearSdCardErrorInfo(ams::sf::Out<fs::StorageErrorInfo> out_sei, ams::sf::Out<s64> out_size, ams::sf::OutBuffer out_buf, s64 size) {
                static_assert(sizeof(::FsStorageErrorInfo) == sizeof(fs::StorageErrorInfo));
                R_RETURN(fsDeviceOperatorGetAndClearSdCardErrorInfo(std::addressof(m_operator), reinterpret_cast<::FsStorageErrorInfo *>(out_sei.GetPointer()), out_size.GetPointer(), out_buf.GetPointer(), out_buf.GetSize(), size));
            }

            Result GetMmcCid(ams::sf::OutBuffer out, s64 size) {
                R_RETURN(fsDeviceOperatorGetMmcCid(std::addressof(m_operator), out.GetPointer(), out.GetSize(), size));
            }

            Result GetMmcSpeedMode(ams::sf::Out<s64> out) {
                R_RETURN(fsDeviceOperatorGetMmcSpeedMode(std::addressof(m_operator), out.GetPointer()));
            }

            Result GetMmcPatrolCount(ams::sf::Out<u32> out) {
                R_RETURN(fsDeviceOperatorGetMmcPatrolCount(std::addressof(m_operator), out.GetPointer()));
            }

            Result GetAndClearMmcErrorInfo(ams::sf::Out<fs::StorageErrorInfo> out_sei, ams::sf::Out<s64> out_size, ams::sf::OutBuffer out_buf, s64 size) {
                static_assert(sizeof(::FsStorageErrorInfo) == sizeof(fs::StorageErrorInfo));
                R_RETURN(fsDeviceOperatorGetAndClearMmcErrorInfo(std::addressof(m_operator), reinterpret_cast<::FsStorageErrorInfo *>(out_sei.GetPointer()), out_size.GetPointer(), out_buf.GetPointer(), out_buf.GetSize(), size));
            }

            Result GetMmcExtendedCsd(ams::sf::OutBuffer out, s64 size) {
                R_RETURN(fsDeviceOperatorGetMmcExtendedCsd(std::addressof(m_operator), out.GetPointer(), out.GetSize(), size));
            }

            Result IsGameCardInserted(ams::sf::Out<bool> out) {
                R_RETURN(fsDeviceOperatorIsGameCardInserted(std::addressof(m_operator), out.GetPointer()));
            }

            Result GetGameCardHandle(ams::sf::Out<u32> out) {
                static_assert(sizeof(::FsGameCardHandle) == sizeof(u32));
                R_RETURN(fsDeviceOperatorGetGameCardHandle(std::addressof(m_operator), reinterpret_cast<::FsGameCardHandle *>(out.GetPointer())));
            }

            Result GetGameCardIdSet(ams::sf::OutBuffer out, s64 size) {
                R_RETURN(fsDeviceOperatorGetGameCardIdSet(std::addressof(m_operator), out.GetPointer(), out.GetSize(), size));
            }

            Result GetGameCardErrorReportInfo(ams::sf::Out<fs::GameCardErrorReportInfo> out) {
                static_assert(sizeof(::FsGameCardErrorReportInfo) == sizeof(fs::GameCardErrorReportInfo));
                R_RETURN(fsDeviceOperatorGetGameCardErrorReportInfo(std::addressof(m_operator), reinterpret_cast<::FsGameCardErrorReportInfo *>(out.GetPointer())));
            }

            Result GetGameCardDeviceId(ams::sf::OutBuffer out, s64 size) {
                R_RETURN(fsDeviceOperatorGetGameCardDeviceId(std::addressof(m_operator), out.GetPointer(), out.GetSize(), size));
            }

            Result SetSpeedEmulationMode(s32 mode) {
                AMS_UNUSED(mode);
                R_THROW(fs::ResultNotImplemented());
            }

            Result GetSpeedEmulationMode(ams::sf::Out<s32> out) {
                AMS_UNUSED(out);
                R_THROW(fs::ResultNotImplemented());
            }

            Result SetApplicationStorageSpeed(s32 speed) {
                AMS_UNUSED(speed);
                R_THROW(fs::ResultNotImplemented());
            }

            Result SetGameCardClockRateForSpeedEmulation(s32 clock_rate) {
                AMS_UNUSED(clock_rate);
                R_THROW(fs::ResultNotImplemented());
            }

            Result ClearGameCardClockRateForSpeedEmulation() {
                R_THROW(fs::ResultNotImplemented());
            }

            Result ClearDeviceSimulationEvent(u32 type) {
                AMS_UNUSED(type);
                R_THROW(fs::ResultNotImplemented());
            }

            Result OpenStorageDeviceManager(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDeviceManager>> out, u8 type) {
                ::Service s;
                R_TRY(serviceDispatchIn(std::addressof(m_operator.s), 800, type,
                    .out_num_objects = 1,
                    .out_objects     = std::addressof(s),
                ));
                out.SetValue(ams::sf::CreateSharedObjectEmplaced<fssrv::sf::IStorageDeviceManager, RemoteStorageDeviceManager>(s));
                R_SUCCEED();
            }
    };
    static_assert(fssrv::sf::IsIDeviceOperator<RemoteDeviceOperator>);
    #endif

}
