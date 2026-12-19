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
#include "dt_fdt.hpp"

namespace ams::dt {

    namespace {

        constexpr u32 FdtMagic     = 0xD00DFEED;
        constexpr u32 FdtBeginNode = 1;
        constexpr u32 FdtEndNode   = 2;
        constexpr u32 FdtProp      = 3;
        constexpr u32 FdtNop       = 4;
        constexpr u32 FdtEnd       = 9;

        constexpr u32 LoadBe32(const void *p) {
            const u8 *b = static_cast<const u8 *>(p);
            return (static_cast<u32>(b[0]) << 24) | (static_cast<u32>(b[1]) << 16) | (static_cast<u32>(b[2]) << 8) | b[3];
        }

        constexpr s32 AlignTag(s32 offset) {
            return (offset + 3) & ~3;
        }

    }

    bool DeviceTree::Initialize(const void *blob, size_t size) {
        const u8 *b = static_cast<const u8 *>(blob);
        if (size < 0x28 || LoadBe32(b) != FdtMagic) {
            return false;
        }

        const u32 total   = LoadBe32(b + 0x04);
        const u32 off_dt  = LoadBe32(b + 0x08);
        const u32 off_str = LoadBe32(b + 0x0C);
        const u32 sz_str  = LoadBe32(b + 0x20);
        const u32 sz_dt   = LoadBe32(b + 0x24);
        if (total > size || off_dt + sz_dt > total || off_str + sz_str > total) {
            return false;
        }

        m_blob         = b;
        m_size         = total;
        m_struct       = b + off_dt;
        m_struct_size  = sz_dt;
        m_strings      = reinterpret_cast<const char *>(b + off_str);
        m_strings_size = sz_str;
        return true;
    }

    u32 DeviceTree::ReadTag(s32 offset, s32 *out_next) const {
        if (offset < 0 || static_cast<size_t>(offset) + 4 > m_struct_size) {
            *out_next = -1;
            return FdtEnd;
        }

        const u32 tag = LoadBe32(m_struct + offset);
        s32 next = offset + 4;
        switch (tag) {
            case FdtBeginNode: {
                const char *name = reinterpret_cast<const char *>(m_struct + next);
                const size_t max = m_struct_size - next;
                next += static_cast<s32>(strnlen(name, max)) + 1;
                break;
            }
            case FdtProp: {
                if (static_cast<size_t>(next) + 8 > m_struct_size) {
                    *out_next = -1;
                    return FdtEnd;
                }
                next += 8 + static_cast<s32>(LoadBe32(m_struct + next));
                break;
            }
            default:
                break;
        }
        *out_next = AlignTag(next);
        return tag;
    }

    bool DeviceTree::IsNode(s32 node) const {
        if (node < 0 || (node & 3) != 0) {
            return false;
        }
        s32 next;
        return this->ReadTag(node, std::addressof(next)) == FdtBeginNode;
    }

    /* libfdt's fdt_next_node: the next node in document order, updating depth (may go negative). */
    s32 DeviceTree::NextNode(s32 offset, s32 *depth) const {
        s32 next = 0;
        if (offset >= 0) {
            if (!this->IsNode(offset)) {
                return fdt::ErrBadOffset;
            }
            this->ReadTag(offset, std::addressof(next));
        }

        while (true) {
            const s32 cur = next;
            const u32 tag = this->ReadTag(cur, std::addressof(next));
            if (next < 0) {
                return fdt::ErrBadOffset;
            }
            switch (tag) {
                case FdtProp:
                case FdtNop:
                    break;
                case FdtBeginNode:
                    if (depth) {
                        ++(*depth);
                    }
                    return cur;
                case FdtEndNode:
                    if (depth && (--(*depth)) < 0) {
                        return cur;
                    }
                    break;
                case FdtEnd:
                default:
                    return fdt::ErrNotFound;
            }
        }
    }

    s32 DeviceTree::GetFirstChild(s32 node) const {
        s32 depth = 0;
        const s32 child = this->NextNode(node, std::addressof(depth));
        if (child < 0 || depth != 1) {
            return child < 0 ? child : fdt::ErrNotFound;
        }
        return child;
    }

    s32 DeviceTree::GetNextSibling(s32 node) const {
        s32 depth = 1;
        s32 cur = node;
        do {
            cur = this->NextNode(cur, std::addressof(depth));
            if (cur < 0) {
                return cur;
            }
            if (depth < 1) {
                return fdt::ErrNotFound;
            }
        } while (depth > 1);
        return cur;
    }

    s32 DeviceTree::GetParent(s32 node) const {
        if (!this->IsNode(node)) {
            return fdt::ErrBadOffset;
        }
        if (node == 0) {
            return fdt::ErrNotFound;
        }

        /* Walk from the root, remembering the open node at each depth. */
        constexpr s32 MaxDepth = 64;
        s32 stack[MaxDepth];
        s32 depth = 0;
        for (s32 cur = 0; cur >= 0; cur = this->NextNode(cur, std::addressof(depth))) {
            if (depth < 0 || depth >= MaxDepth) {
                break;
            }
            stack[depth] = cur;
            if (cur == node) {
                return depth > 0 ? stack[depth - 1] : fdt::ErrNotFound;
            }
        }
        return fdt::ErrBadOffset;
    }

    const char *DeviceTree::GetName(s32 node) const {
        if (!this->IsNode(node)) {
            return nullptr;
        }
        return reinterpret_cast<const char *>(m_struct + node + 4);
    }

    s32 DeviceTree::GetSubnode(s32 parent, const char *name, size_t name_len) const {
        /* As fdt_subnode_offset_namelen: "foo" matches "foo" and "foo@unit". */
        const bool has_unit = std::memchr(name, '@', name_len) != nullptr;
        for (s32 child = this->GetFirstChild(parent); child >= 0; child = this->GetNextSibling(child)) {
            const char *child_name = this->GetName(child);
            if (std::strncmp(child_name, name, name_len) != 0) {
                continue;
            }
            const char end = child_name[name_len];
            if (end == 0 || (!has_unit && end == '@')) {
                return child;
            }
        }
        return fdt::ErrNotFound;
    }

    s32 DeviceTree::GetNodeByPath(s32 start, const char *path) const {
        s32 node = start;
        if (path[0] == '/') {
            node = 0;
        }
        if (!this->IsNode(node)) {
            return fdt::ErrBadOffset;
        }

        const char *p = path;
        while (*p) {
            while (*p == '/') {
                ++p;
            }
            if (*p == 0) {
                break;
            }
            const char *end = std::strchr(p, '/');
            const size_t len = end ? static_cast<size_t>(end - p) : std::strlen(p);
            node = this->GetSubnode(node, p, len);
            if (node < 0) {
                return node;
            }
            p += len;
        }
        return node;
    }

    const void *DeviceTree::GetProperty(s32 node, const char *name, s32 *out_len) const {
        if (!this->IsNode(node)) {
            if (out_len) { *out_len = fdt::ErrBadOffset; }
            return nullptr;
        }

        s32 next;
        this->ReadTag(node, std::addressof(next));
        while (next >= 0) {
            const s32 cur = next;
            const u32 tag = this->ReadTag(cur, std::addressof(next));
            if (tag == FdtNop) {
                continue;
            }
            if (tag != FdtProp) {
                break;
            }

            const u32 len  = LoadBe32(m_struct + cur + 4);
            const u32 noff = LoadBe32(m_struct + cur + 8);
            if (noff < m_strings_size && std::strcmp(m_strings + noff, name) == 0) {
                if (out_len) { *out_len = static_cast<s32>(len); }
                return m_struct + cur + 12;
            }
        }

        if (out_len) { *out_len = fdt::ErrNotFound; }
        return nullptr;
    }

    s32 DeviceTree::FindPhandle(u32 phandle) const {
        if (phandle == 0 || phandle == 0xFFFFFFFF) {
            return fdt::ErrNotFound;
        }
        for (s32 node = 0; node >= 0; node = this->NextNode(node, nullptr)) {
            for (const char *name : { "phandle", "linux,phandle" }) {
                s32 len = 0;
                const u8 *p = static_cast<const u8 *>(this->GetProperty(node, name, std::addressof(len)));
                if (p != nullptr && len == 4 && ((static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) | (static_cast<u32>(p[2]) << 8) | p[3]) == phandle) {
                    return node;
                }
            }
        }
        return fdt::ErrNotFound;
    }

    s32 DeviceTree::FindCompatible(s32 start, const char *compatible) const {
        /* As fdt_node_offset_by_compatible: nodes after start (or from the root when start is -1). */
        const size_t want = std::strlen(compatible);
        s32 node = start;
        if (start < 0) {
            node = 0;
        } else {
            node = this->NextNode(start, nullptr);
        }

        for (; node >= 0; node = this->NextNode(node, nullptr)) {
            s32 len = 0;
            const char *list = static_cast<const char *>(this->GetProperty(node, "compatible", std::addressof(len)));
            for (s32 i = 0; list != nullptr && i < len; ) {
                const size_t entry_len = strnlen(list + i, len - i);
                if (entry_len == want && std::memcmp(list + i, compatible, want) == 0) {
                    return node;
                }
                i += static_cast<s32>(entry_len) + 1;
            }
        }
        return fdt::ErrNotFound;
    }

    s32 DeviceTree::GetPath(s32 node, char *dst, size_t dst_size) const {
        if (!this->IsNode(node)) {
            return fdt::ErrBadOffset;
        }

        /* Collect the ancestors, then print root to leaf. */
        constexpr s32 MaxDepth = 64;
        s32 chain[MaxDepth];
        s32 count = 0;
        for (s32 cur = node; cur > 0 && count < MaxDepth; cur = this->GetParent(cur)) {
            chain[count++] = cur;
        }

        size_t pos = 0;
        if (count == 0) {
            if (dst_size < 2) {
                return fdt::ErrNoSpace;
            }
            dst[0] = '/';
            dst[1] = 0;
            return 1;
        }
        for (s32 i = count - 1; i >= 0; --i) {
            const char *name = this->GetName(chain[i]);
            const size_t len = std::strlen(name);
            if (pos + 1 + len + 1 > dst_size) {
                return fdt::ErrNoSpace;
            }
            dst[pos++] = '/';
            std::memcpy(dst + pos, name, len);
            pos += len;
        }
        dst[pos] = 0;
        return static_cast<s32>(pos);
    }

    s32 DeviceTree::GetCells(s32 node, const char *name, s32 default_value) const {
        s32 len = 0;
        const void *p = this->GetProperty(node, name, std::addressof(len));
        if (p == nullptr) {
            return default_value;
        }
        if (len != 4) {
            return fdt::ErrBadNCells;
        }
        return static_cast<s32>(LoadBe32(p));
    }

    s32 DeviceTree::GetAddressCells(s32 node) const {
        const s32 parent = this->GetParent(node);
        return this->GetCells(parent < 0 ? 0 : parent, "#address-cells", 2);
    }

    s32 DeviceTree::GetSizeCells(s32 node) const {
        const s32 parent = this->GetParent(node);
        return this->GetCells(parent < 0 ? 0 : parent, "#size-cells", 1);
    }

    s32 DeviceTree::GetInterruptCells(s32 node) const {
        /* The interrupt parent is the node's interrupt-parent phandle or the nearest ancestor's. */
        for (s32 cur = node; cur >= 0; cur = this->GetParent(cur)) {
            s32 len = 0;
            const void *ip = this->GetProperty(cur, "interrupt-parent", std::addressof(len));
            if (ip != nullptr && len == 4) {
                const u32 phandle = LoadBe32(ip);
                for (s32 n = 0; n >= 0; n = this->NextNode(n, nullptr)) {
                    s32 plen = 0;
                    const void *ph = this->GetProperty(n, "phandle", std::addressof(plen));
                    if (ph != nullptr && plen == 4 && LoadBe32(ph) == phandle) {
                        return this->GetCells(n, "#interrupt-cells", fdt::ErrBadNCells);
                    }
                }
                return fdt::ErrNotFound;
            }
            if (cur == 0) {
                break;
            }
        }
        return fdt::ErrNotFound;
    }

}
