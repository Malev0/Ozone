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
#include "dt_service.hpp"

namespace ams::dt {

    void Log(const char *fmt, ...);

    namespace {

        constinit const DeviceTree *g_tree = nullptr;

        /* dt results are module 28. From the firmware's clients (pcv):                          */
        /*   description 1 (0x21c): a node lookup found no node (child by path, first child,     */
        /*                          next sibling); pcv treats it as "absent" / end of a list.   */
        /*   description 2 (0x41c): a property is missing, or the root's parent was requested.  */
        /* GetNode's miss is assumed to be description 1 too. Other libfdt errors are assumed   */
        /* to map to 1 - error (unconfirmed).                                                   */
        constexpr u32 ResultModule = 28;
        constexpr u32 ResultDescriptionNodeNotFound = 1;

        Result MakeNodeNotFoundResult() {
            return result::impl::MakeResult(result::impl::ResultTraits::MakeValue(ResultModule, ResultDescriptionNodeNotFound));
        }

        /* Every failed request is logged with its arguments: clients treat some misses as fatal. */
        constinit char g_call[0x140] = {};

        void SetCall(const char *command, s32 node, const char *str = nullptr) {
            if (str != nullptr) {
                util::TSNPrintf(g_call, sizeof(g_call), "%s(node 0x%x, \"%s\")", command, node, str);
            } else {
                util::TSNPrintf(g_call, sizeof(g_call), "%s(node 0x%x)", command, node);
            }
        }

        Result MakeFdtResult(s32 err) {
            AMS_ASSERT(err < 0);
            Log("[dt] %s -> fdt error %d\n", g_call, err);
            return result::impl::MakeResult(result::impl::ResultTraits::MakeValue(ResultModule, static_cast<u32>(1 - err)));
        }

        /* Copies a client string buffer, which may or may not include its terminator. */
        bool CopyString(char *dst, size_t dst_size, const tipc::InBuffer &buf) {
            const size_t len = strnlen(reinterpret_cast<const char *>(buf.GetPointer()), buf.GetSize());
            if (len + 1 > dst_size) {
                return false;
            }
            std::memcpy(dst, buf.GetPointer(), len);
            dst[len] = 0;
            return true;
        }

        u64 ReadCells(const u8 *p, s32 cells) {
            u64 value = 0;
            for (s32 i = 0; i < cells; ++i) {
                value = (value << 32) | ((static_cast<u32>(p[4 * i]) << 24) | (static_cast<u32>(p[4 * i + 1]) << 16) | (static_cast<u32>(p[4 * i + 2]) << 8) | p[4 * i + 3]);
            }
            return value;
        }

        void WriteLittleEndian(u8 *dst, u32 width, u64 value) {
            for (u32 i = 0; i < width; ++i) {
                dst[i] = i < sizeof(value) ? static_cast<u8>(value >> (8 * i)) : 0;
            }
        }

        constexpr bool IsValidWidth(u32 width) {
            return width == 1 || width == 2 || width == 4 || width == 8 || width == 16;
        }

    }

    void SetDeviceTree(const DeviceTree *tree) {
        g_tree = tree;
    }

    Result DeviceTreeService::GetNode(tipc::Out<s32> out, const tipc::InBuffer &path) {
        char str[0x200];
        R_UNLESS(CopyString(str, sizeof(str), path), MakeFdtResult(fdt::ErrBadPath));

        SetCall("GetNode", 0, str);

        const s32 node = g_tree->GetNodeByPath(0, str);
        Log("[dt] GetNode(\"%s\") -> %d\n", str, node);
        R_UNLESS(node != fdt::ErrNotFound, MakeNodeNotFoundResult());
        R_UNLESS(node >= 0, MakeFdtResult(node));
        *out = node;
        R_SUCCEED();
    }

    Result DeviceTreeService::GetNodeByPhandle(tipc::Out<s32> out, u32 phandle) {
        /* Command 1. usb.gen2 resolves the USB-C port's controller ("pd-controller", phandle 5). */
        SetCall("GetNodeByPhandle", static_cast<s32>(phandle));
        const s32 node = g_tree->FindPhandle(phandle);
        R_UNLESS(node != fdt::ErrNotFound, MakeNodeNotFoundResult());
        R_UNLESS(node >= 0, MakeFdtResult(node));
        *out = node;
        R_SUCCEED();
    }

    Result DeviceTreeService::GetParent(tipc::Out<s32> out, s32 node) {
        SetCall("GetParent", node);
        const s32 parent = g_tree->GetParent(node);
        R_UNLESS(parent >= 0, MakeFdtResult(parent));
        *out = parent;
        R_SUCCEED();
    }

    Result DeviceTreeService::GetChildByPath(tipc::Out<s32> out, const tipc::InBuffer &path, s32 node) {
        char str[0x200];
        R_UNLESS(CopyString(str, sizeof(str), path), MakeFdtResult(fdt::ErrBadPath));

        SetCall("GetChildByPath", node, str);

        const s32 child = g_tree->GetNodeByPath(node, str);
        R_UNLESS(child != fdt::ErrNotFound, MakeNodeNotFoundResult());
        R_UNLESS(child >= 0, MakeFdtResult(child));
        *out = child;
        R_SUCCEED();
    }

    Result DeviceTreeService::GetChildren(tipc::Out<s32> out, const tipc::OutBuffer &buf, s32 count, s32 node) {
        SetCall("GetChildren", node);
        /* Layout from usb's client: an array of count child node offsets; returns how many were written. */
        R_UNLESS(count >= 0, MakeFdtResult(fdt::ErrBadValue));
        R_UNLESS(buf.GetSize() >= static_cast<size_t>(count) * sizeof(s32), MakeFdtResult(fdt::ErrNoSpace));

        s32 written = 0;
        s32 child = g_tree->GetFirstChild(node);
        for (; child >= 0 && written < count; child = g_tree->GetNextSibling(child)) {
            std::memcpy(buf.GetPointer() + written * sizeof(s32), std::addressof(child), sizeof(child));
            ++written;
        }
        R_UNLESS(child >= 0 || child == fdt::ErrNotFound, MakeFdtResult(child));
        *out = written;
        R_SUCCEED();
    }

    /* Command 9 (from Bus): whether a node is usable. Bus skips a controller when this is   */
    /* false; it asked about /i2c@3160000, whose status is "disabled". Standard device tree    */
    /* semantics are assumed: no status property, "okay" or "ok" means enabled.                */
    Result DeviceTreeService::IsNodeEnabled(tipc::Out<bool> out, s32 node) {
        SetCall("IsNodeEnabled", node, "");

        s32 len = 0;
        const char *status = static_cast<const char *>(g_tree->GetProperty(node, "status", std::addressof(len)));
        if (status == nullptr) {
            R_UNLESS(len == fdt::ErrNotFound, MakeFdtResult(len));
            *out = true;
            R_SUCCEED();
        }

        const auto Is = [&](const char *v) { return static_cast<size_t>(len) == std::strlen(v) + 1 && std::memcmp(status, v, len) == 0; };
        *out = Is("okay") || Is("ok");
        R_SUCCEED();
    }

    Result DeviceTreeService::HasProperty(tipc::Out<bool> out, const tipc::InBuffer &name, s32 node) {
        char str[0x100];
        R_UNLESS(CopyString(str, sizeof(str), name), MakeFdtResult(fdt::ErrBadValue));

        SetCall("HasProperty", node, str);

        s32 len = 0;
        const bool found = g_tree->GetProperty(node, str, std::addressof(len)) != nullptr;
        R_UNLESS(found || len == fdt::ErrNotFound, MakeFdtResult(len));
        *out = found;
        R_SUCCEED();
    }

    Result DeviceTreeService::GetPropertySize(tipc::Out<u32> out, const tipc::InBuffer &name, s32 node) {
        char str[0x100];
        R_UNLESS(CopyString(str, sizeof(str), name), MakeFdtResult(fdt::ErrBadValue));

        SetCall("GetPropertySize", node, str);

        s32 len = 0;
        R_UNLESS(g_tree->GetProperty(node, str, std::addressof(len)) != nullptr, MakeFdtResult(len));
        *out = static_cast<u32>(len);
        R_SUCCEED();
    }

    Result DeviceTreeService::GetProperty(tipc::Out<u32> out, const tipc::InBuffer &name, const tipc::OutBuffer &buf, s32 node, u32 offset) {
        char str[0x100];
        R_UNLESS(CopyString(str, sizeof(str), name), MakeFdtResult(fdt::ErrBadValue));

        SetCall("GetProperty", node, str);

        s32 len = 0;
        const u8 *value = static_cast<const u8 *>(g_tree->GetProperty(node, str, std::addressof(len)));
        R_UNLESS(value != nullptr, MakeFdtResult(len));
        R_UNLESS(offset <= static_cast<u32>(len), MakeFdtResult(fdt::ErrBadValue));

        const size_t copy = std::min<size_t>(buf.GetSize(), static_cast<u32>(len) - offset);
        std::memcpy(buf.GetPointer(), value + offset, copy);
        *out = static_cast<u32>(copy);
        R_SUCCEED();
    }

    Result DeviceTreeService::GetInterruptCount(tipc::Out<s32> out, s32 node) {
        SetCall("GetInterruptCount", node);
        const s32 cells = g_tree->GetInterruptCells(node);
        R_UNLESS(cells > 0, MakeFdtResult(cells < 0 ? cells : fdt::ErrBadNCells));

        s32 len = 0;
        const void *p = g_tree->GetProperty(node, "interrupts", std::addressof(len));
        *out = p != nullptr ? len / (cells * 4) : 0;
        R_SUCCEED();
    }

    Result DeviceTreeService::GetInterrupts(tipc::Out<s32> out, const tipc::OutBuffer &buf, s32 count, s32 node, s32 index) {
        SetCall("GetInterrupts", node);
        /* Each entry is three u32s. Word 0 is the GIC interrupt id the client passes to          */
        /* svcCreateInterruptEvent: SPI n is n + 32 and PPI n is n + 16 (Bus's permitted IRQs     */
        /* match this). Words 1 and 2 are inferred: the trigger flags cell, then 0.              */
        constexpr size_t EntrySize = 3 * sizeof(u32);
        R_UNLESS(count >= 0 && index >= 0, MakeFdtResult(fdt::ErrBadValue));
        R_UNLESS(buf.GetSize() >= static_cast<size_t>(count) * EntrySize, MakeFdtResult(fdt::ErrNoSpace));

        const s32 cells = g_tree->GetInterruptCells(node);
        R_UNLESS(cells > 0, MakeFdtResult(cells < 0 ? cells : fdt::ErrBadNCells));

        s32 len = 0;
        const u8 *p = static_cast<const u8 *>(g_tree->GetProperty(node, "interrupts", std::addressof(len)));
        R_UNLESS(p != nullptr, MakeFdtResult(len));

        const s32 total = len / (cells * 4);
        s32 written = 0;
        for (s32 i = index; i < total && written < count; ++i, ++written) {
            u32 entry[3] = {};
            const u8 *spec = p + i * cells * 4;
            if (cells >= 3) {
                const u32 type   = static_cast<u32>(ReadCells(spec, 1));
                const u32 number = static_cast<u32>(ReadCells(spec + 4, 1));
                entry[0] = number + (type == 1 ? 16 : 32);
                entry[1] = static_cast<u32>(ReadCells(spec + 8, 1));
            } else {
                entry[0] = static_cast<u32>(ReadCells(spec, 1));
            }
            std::memcpy(buf.GetPointer() + written * EntrySize, entry, EntrySize);
        }
        *out = written;
        R_SUCCEED();
    }

    Result DeviceTreeService::GetRegisters(tipc::Out<s32> out, const tipc::OutBuffer &addresses, const tipc::OutBuffer &sizes, s32 count, s32 node, u32 address_width, u32 size_width, s32 index, u8 flags) {
        SetCall("GetRegisters", node);
        R_UNLESS(count >= 0 && index >= 0, MakeFdtResult(fdt::ErrBadValue));
        R_UNLESS(addresses.GetSize() == 0 || IsValidWidth(address_width), MakeFdtResult(fdt::ErrBadValue));
        R_UNLESS(sizes.GetSize() == 0 || IsValidWidth(size_width), MakeFdtResult(fdt::ErrBadValue));
        R_UNLESS(addresses.GetSize() == 0 || addresses.GetSize() >= static_cast<size_t>(count) * address_width, MakeFdtResult(fdt::ErrNoSpace));
        R_UNLESS(sizes.GetSize() == 0 || sizes.GetSize() >= static_cast<size_t>(count) * size_width, MakeFdtResult(fdt::ErrNoSpace));
        if (flags != 0) {
            Log("[dt] GetRegisters(node 0x%x): flags 0x%x not understood, ignored\n", node, flags);
        }

        const s32 ac = g_tree->GetAddressCells(node);
        const s32 sc = g_tree->GetSizeCells(node);
        R_UNLESS(ac >= 0 && sc >= 0 && ac <= 2 && sc <= 2, MakeFdtResult(fdt::ErrBadNCells));

        s32 len = 0;
        const u8 *reg = static_cast<const u8 *>(g_tree->GetProperty(node, "reg", std::addressof(len)));
        R_UNLESS(reg != nullptr, MakeFdtResult(len));

        const s32 entry = (ac + sc) * 4;
        const s32 total = entry > 0 ? len / entry : 0;
        s32 written = 0;
        for (s32 i = index; i < total && written < count; ++i, ++written) {
            const u8 *e = reg + i * entry;
            if (addresses.GetSize() != 0) {
                WriteLittleEndian(addresses.GetPointer() + written * address_width, address_width, ReadCells(e, ac));
            }
            if (sizes.GetSize() != 0) {
                WriteLittleEndian(sizes.GetPointer() + written * size_width, size_width, ReadCells(e + ac * 4, sc));
            }
        }
        *out = written;
        R_SUCCEED();
    }

    Result DeviceTreeService::GetFirstChild(tipc::Out<s32> out, s32 node) {
        SetCall("GetFirstChild", node);
        const s32 child = g_tree->GetFirstChild(node);
        R_UNLESS(child != fdt::ErrNotFound, MakeNodeNotFoundResult());
        R_UNLESS(child >= 0, MakeFdtResult(child));
        *out = child;
        R_SUCCEED();
    }

    Result DeviceTreeService::GetNextSibling(tipc::Out<s32> out, s32 node) {
        SetCall("GetNextSibling", node);
        const s32 sibling = g_tree->GetNextSibling(node);
        R_UNLESS(sibling != fdt::ErrNotFound, MakeNodeNotFoundResult());
        R_UNLESS(sibling >= 0, MakeFdtResult(sibling));
        *out = sibling;
        R_SUCCEED();
    }

    Result DeviceTreeService::GetPath(const tipc::OutBuffer &buf, s32 node) {
        SetCall("GetPath", node);
        const s32 len = g_tree->GetPath(node, reinterpret_cast<char *>(buf.GetPointer()), buf.GetSize());
        R_UNLESS(len >= 0, MakeFdtResult(len));
        R_SUCCEED();
    }

    Result DeviceTreeService::FindCompatibleNode(tipc::Out<s32> out_node, tipc::Out<s32> out_index, const tipc::InBuffer &compatible, s32 start) {
        /* The buffer is a list of NUL-terminated compatible strings (Bus passes                        */
        /* "nvidia,tegra239-gpio\0nvidia,tegra239-gpio-aon\0"). The result is the first node after     */
        /* start that matches any of them, and the index of the string it matched: Bus uses the index   */
        /* to pick the controller type. A miss is not an error: callers loop until the index goes       */
        /* negative.                                                                                    */
        const char *list = reinterpret_cast<const char *>(compatible.GetPointer());
        const size_t list_size = compatible.GetSize();

        s32 best_node = fdt::ErrNotFound, best_index = fdt::ErrNotFound;
        s32 index = 0;
        for (size_t pos = 0; pos < list_size && list[pos] != '\0'; ++index) {
            char str[0x100];
            const size_t len = strnlen(list + pos, list_size - pos);
            R_UNLESS(len < sizeof(str), MakeFdtResult(fdt::ErrBadValue));
            std::memcpy(str, list + pos, len);
            str[len] = '\0';
            pos += len + 1;

            SetCall("FindCompatibleNode", start, str);
            const s32 node = g_tree->FindCompatible(start, str);
            if (node >= 0 && (best_node < 0 || node < best_node)) {
                best_node  = node;
                best_index = index;
            }
        }

        *out_node  = best_node;
        *out_index = best_index;
        Log("[dt] FindCompatibleNode(\"%s\"%s, from 0x%x) -> %d, index %d\n", list, index > 1 ? " + more" : "", start, best_node, best_index);
        R_SUCCEED();
    }

    Result DeviceTreeService::ProcessDefaultServiceCommand(const tipc::MessageBuffer &message_buffer) {
        AMS_UNUSED(message_buffer);
        const u32 *words = static_cast<const u32 *>(static_cast<const void *>(tipc::GetMessageBuffer()));
        Log("[dt] unimplemented command %u: %08x %08x | %08x %08x %08x %08x %08x %08x %08x %08x\n",
            (words[0] & 0xFFFF) - 0x10, words[0], words[1], words[2], words[3], words[4], words[5], words[6], words[7], words[8], words[9]);
        R_THROW(tipc::ResultInvalidMethod());
    }

}
