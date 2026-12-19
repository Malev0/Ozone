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
#include "dt_fdt.hpp"

/* The Switch 2 "dt" service: read-only device tree access, a TIPC port of libfdt.               */
/* Command layouts are taken from the firmware's own clients (pcv, Bus) and SwitchBrew:          */
/* https://www.switchbrew.org/wiki/Switch_2:_DT_services                                         */
/* Commands 6, 8, 17, 22, 25 and 26 have no known client and are logged when called.           */

#define AMS_DT_I_DEVICE_TREE_INTERFACE_INFO(C, H)                                                                                                                                                              \
    AMS_TIPC_METHOD_INFO(C, H,  0, Result, GetNode,            (tipc::Out<s32> out, const tipc::InBuffer &path),                                                                       (out, path))             \
    AMS_TIPC_METHOD_INFO(C, H,  1, Result, GetNodeByPhandle,   (tipc::Out<s32> out, u32 phandle),                                                                                      (out, phandle))          \
    AMS_TIPC_METHOD_INFO(C, H,  4, Result, GetParent,          (tipc::Out<s32> out, s32 node),                                                                                         (out, node))             \
    AMS_TIPC_METHOD_INFO(C, H,  5, Result, GetChildByPath,     (tipc::Out<s32> out, const tipc::InBuffer &path, s32 node),                                                             (out, path, node))       \
    AMS_TIPC_METHOD_INFO(C, H,  7, Result, GetChildren,        (tipc::Out<s32> out, const tipc::OutBuffer &buf, s32 count, s32 node),                                                  (out, buf, count, node)) \
    AMS_TIPC_METHOD_INFO(C, H,  9, Result, IsNodeEnabled,      (tipc::Out<bool> out, s32 node),                                                                                        (out, node))             \
    AMS_TIPC_METHOD_INFO(C, H, 10, Result, HasProperty,        (tipc::Out<bool> out, const tipc::InBuffer &name, s32 node),                                                            (out, name, node))       \
    AMS_TIPC_METHOD_INFO(C, H, 11, Result, GetPropertySize,    (tipc::Out<u32> out, const tipc::InBuffer &name, s32 node),                                                             (out, name, node))       \
    AMS_TIPC_METHOD_INFO(C, H, 12, Result, GetProperty,        (tipc::Out<u32> out, const tipc::InBuffer &name, const tipc::OutBuffer &buf, s32 node, u32 offset),                     (out, name, buf, node, offset)) \
    AMS_TIPC_METHOD_INFO(C, H, 15, Result, GetInterruptCount,  (tipc::Out<s32> out, s32 node),                                                                                         (out, node))             \
    AMS_TIPC_METHOD_INFO(C, H, 16, Result, GetInterrupts,      (tipc::Out<s32> out, const tipc::OutBuffer &buf, s32 count, s32 node, s32 index),                                       (out, buf, count, node, index)) \
    AMS_TIPC_METHOD_INFO(C, H, 18, Result, GetRegisters,       (tipc::Out<s32> out, const tipc::OutBuffer &addresses, const tipc::OutBuffer &sizes, s32 count, s32 node, u32 address_width, u32 size_width, s32 index, u8 flags), (out, addresses, sizes, count, node, address_width, size_width, index, flags)) \
    AMS_TIPC_METHOD_INFO(C, H, 19, Result, GetFirstChild,      (tipc::Out<s32> out, s32 node),                                                                                         (out, node))             \
    AMS_TIPC_METHOD_INFO(C, H, 20, Result, GetNextSibling,     (tipc::Out<s32> out, s32 node),                                                                                         (out, node))             \
    AMS_TIPC_METHOD_INFO(C, H, 21, Result, GetPath,            (const tipc::OutBuffer &buf, s32 node),                                                                                 (buf, node))             \
    AMS_TIPC_METHOD_INFO(C, H, 24, Result, FindCompatibleNode, (tipc::Out<s32> out_node, tipc::Out<s32> out_index, const tipc::InBuffer &compatible, s32 start),                       (out_node, out_index, compatible, start))

AMS_TIPC_DEFINE_INTERFACE(ams::dt::impl, IDeviceTreeInterface, AMS_DT_I_DEVICE_TREE_INTERFACE_INFO)

namespace ams::dt {

    void SetDeviceTree(const DeviceTree *tree);

    class DeviceTreeService {
        public:
            Result GetNode(tipc::Out<s32> out, const tipc::InBuffer &path);
            Result GetNodeByPhandle(tipc::Out<s32> out, u32 phandle);
            Result GetParent(tipc::Out<s32> out, s32 node);
            Result GetChildByPath(tipc::Out<s32> out, const tipc::InBuffer &path, s32 node);
            Result GetChildren(tipc::Out<s32> out, const tipc::OutBuffer &buf, s32 count, s32 node);
            Result IsNodeEnabled(tipc::Out<bool> out, s32 node);
            Result HasProperty(tipc::Out<bool> out, const tipc::InBuffer &name, s32 node);
            Result GetPropertySize(tipc::Out<u32> out, const tipc::InBuffer &name, s32 node);
            Result GetProperty(tipc::Out<u32> out, const tipc::InBuffer &name, const tipc::OutBuffer &buf, s32 node, u32 offset);
            Result GetInterruptCount(tipc::Out<s32> out, s32 node);
            Result GetInterrupts(tipc::Out<s32> out, const tipc::OutBuffer &buf, s32 count, s32 node, s32 index);
            Result GetRegisters(tipc::Out<s32> out, const tipc::OutBuffer &addresses, const tipc::OutBuffer &sizes, s32 count, s32 node, u32 address_width, u32 size_width, s32 index, u8 flags);
            Result GetFirstChild(tipc::Out<s32> out, s32 node);
            Result GetNextSibling(tipc::Out<s32> out, s32 node);
            Result GetPath(const tipc::OutBuffer &buf, s32 node);
            Result FindCompatibleNode(tipc::Out<s32> out_node, tipc::Out<s32> out_index, const tipc::InBuffer &compatible, s32 start);

            /* Commands without a known layout: log the raw request so its clients show it. */
            Result ProcessDefaultServiceCommand(const tipc::MessageBuffer &message_buffer);
    };
    static_assert(impl::IsIDeviceTreeInterface<DeviceTreeService>);

}
