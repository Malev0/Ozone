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
#include <vapours.hpp>
#include <stratosphere/sf.hpp>
#include <stratosphere/fs/fs_error_info.hpp>
#include <stratosphere/fs/fs_game_card.hpp>
#include <stratosphere/fssrv/sf/fssrv_sf_i_event_notifier.hpp>
#include <stratosphere/fssrv/sf/fssrv_sf_istorage.hpp>

/* [S2] nn::fssrv::storage::sf::IStorageDeviceOperator. Argument lists are read from the */
/* client proxy in erpt (23.0.1): every command ends with the operation ID. The buffers    */
/* carry attribute 0x45/0x46 and arrive with HIPC buffer mode 1 (NonSecure).              */
#define AMS_FSSRV_I_STORAGE_DEVICE_OPERATOR_INTERFACE_INFO(C, H) \
    AMS_SF_METHOD_INFO(C, H,  0, Result, Operate,       (u32 op),                                                                                                                                                (op))                                          \
    AMS_SF_METHOD_INFO(C, H,  1, Result, OperateIn,     (const ams::sf::InNonSecureBuffer &in, s64 offset, s64 size, u32 op),                                                                                             (in, offset, size, op))                        \
    AMS_SF_METHOD_INFO(C, H, 10, Result, OperateOut,    (ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, u32 op),                                                                                     (out_size, out, op))                           \
    AMS_SF_METHOD_INFO(C, H, 11, Result, OperateOut2,   (ams::sf::Out<s64> out_size1, const ams::sf::OutNonSecureBuffer &out1, ams::sf::Out<s64> out_size2, const ams::sf::OutNonSecureBuffer &out2, u32 op),                      (out_size1, out1, out_size2, out2, op))        \
    AMS_SF_METHOD_INFO(C, H, 20, Result, OperateInOut,  (ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, const ams::sf::InNonSecureBuffer &in, s64 offset, s64 size, u32 op),                                  (out_size, out, in, offset, size, op))         \
    AMS_SF_METHOD_INFO(C, H, 21, Result, OperateIn2Out, (ams::sf::Out<s64> out_size, const ams::sf::OutNonSecureBuffer &out, const ams::sf::InNonSecureBuffer &in1, const ams::sf::InNonSecureBuffer &in2, s64 offset, s64 size, u32 op), (out_size, out, in1, in2, offset, size, op))

AMS_SF_DEFINE_INTERFACE(ams::fssrv::sf, IStorageDeviceOperator, AMS_FSSRV_I_STORAGE_DEVICE_OPERATOR_INTERFACE_INFO, 0x2B4C6E91)

/* [S2] nn::fssrv::storage::sf::IStorageDeviceManager, from IDeviceOperator command 800.    */
/* Only the commands seen so far are listed; per SwitchBrew, the real FS returns           */
/* 0x313802 (UnsupportedOperation) from OpenDetectionEvent, 3, OpenStorage and Invalidate. */
#define AMS_FSSRV_I_STORAGE_DEVICE_MANAGER_INTERFACE_INFO(C, H) \
    AMS_SF_METHOD_INFO(C, H,   0, Result, IsInserted,         (ams::sf::Out<bool> out),                                                   (out)) \
    AMS_SF_METHOD_INFO(C, H,   2, Result, OpenDetectionEvent, (ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out),      (out)) \
    AMS_SF_METHOD_INFO(C, H,   3, Result, OpenEventNotifier3, (ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out),      (out)) \
    AMS_SF_METHOD_INFO(C, H,  10, Result, OpenOperator,       (ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDeviceOperator>> out), (out)) \
    AMS_SF_METHOD_INFO(C, H,  20, Result, OpenDevice,         (u64 id),                                                                    (id))  \
    AMS_SF_METHOD_INFO(C, H,  21, Result, OpenStorage,        (ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out),            (out)) \
    AMS_SF_METHOD_INFO(C, H,  34, Result, Invalidate,         (),                                                                          ())

AMS_SF_DEFINE_INTERFACE(ams::fssrv::sf, IStorageDeviceManager, AMS_FSSRV_I_STORAGE_DEVICE_MANAGER_INTERFACE_INFO, 0x5D1E3A27)

/* TODO */
/* ACCURATE_TO_VERSION: 13.4.0.0 */
#define AMS_FSSRV_I_DEVICE_OPERATOR_INTERFACE_INFO(C, H) \
    AMS_SF_METHOD_INFO(C, H,   0, Result, IsSdCardInserted,           (ams::sf::Out<bool> out),                                                                                       (out))                              \
    AMS_SF_METHOD_INFO(C, H,   1, Result, GetSdCardSpeedMode,         (ams::sf::Out<s64> out),                                                                                        (out))                              \
    AMS_SF_METHOD_INFO(C, H,   2, Result, GetSdCardCid,               (ams::sf::OutBuffer out, s64 size),                                                                             (out, size))                        \
    AMS_SF_METHOD_INFO(C, H,   3, Result, GetSdCardUserAreaSize,      (ams::sf::Out<s64> out),                                                                                        (out))                              \
    AMS_SF_METHOD_INFO(C, H,   4, Result, GetSdCardProtectedAreaSize, (ams::sf::Out<s64> out),                                                                                        (out))                              \
    AMS_SF_METHOD_INFO(C, H,   5, Result, GetAndClearSdCardErrorInfo, (ams::sf::Out<fs::StorageErrorInfo> out_sei, ams::sf::Out<s64> out_size, ams::sf::OutBuffer out_buf, s64 size), (out_sei, out_size, out_buf, size)) \
    AMS_SF_METHOD_INFO(C, H, 100, Result, GetMmcCid,                  (ams::sf::OutBuffer out, s64 size),                                                                             (out, size))                        \
    AMS_SF_METHOD_INFO(C, H, 101, Result, GetMmcSpeedMode,            (ams::sf::Out<s64> out),                                                                                        (out))                              \
    AMS_SF_METHOD_INFO(C, H, 112, Result, GetMmcPatrolCount,          (ams::sf::Out<u32> out),                                                                                        (out))                              \
    AMS_SF_METHOD_INFO(C, H, 113, Result, GetAndClearMmcErrorInfo,    (ams::sf::Out<fs::StorageErrorInfo> out_sei, ams::sf::Out<s64> out_size, ams::sf::OutBuffer out_buf, s64 size), (out_sei, out_size, out_buf, size)) \
    AMS_SF_METHOD_INFO(C, H, 114, Result, GetMmcExtendedCsd,          (ams::sf::OutBuffer out, s64 size),                                                                             (out, size))                        \
    AMS_SF_METHOD_INFO(C, H, 200, Result, IsGameCardInserted,         (ams::sf::Out<bool> out),                                                                                       (out))                              \
    AMS_SF_METHOD_INFO(C, H, 202, Result, GetGameCardHandle,          (ams::sf::Out<u32> out),                                                                                        (out))                              \
    AMS_SF_METHOD_INFO(C, H, 208, Result, GetGameCardIdSet,           (ams::sf::OutBuffer out, s64 size),                                                                             (out, size))                        \
    AMS_SF_METHOD_INFO(C, H, 217, Result, GetGameCardErrorReportInfo, (ams::sf::Out<fs::GameCardErrorReportInfo> out),                                                                (out))                              \
    AMS_SF_METHOD_INFO(C, H, 218, Result, GetGameCardDeviceId,        (ams::sf::OutBuffer out, s64 size),                                                                             (out, size))                        \
    AMS_SF_METHOD_INFO(C, H, 800, Result, OpenStorageDeviceManager,   (ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorageDeviceManager>> out, u8 type),                          (out, type))

AMS_SF_DEFINE_INTERFACE(ams::fssrv::sf, IDeviceOperator, AMS_FSSRV_I_DEVICE_OPERATOR_INTERFACE_INFO, 0x1484E21C)
