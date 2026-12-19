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

namespace ams::dt {

    /* Read-only flattened device tree access with libfdt's conventions: a node is the offset of */
    /* its FDT_BEGIN_NODE tag from the start of the structure block (the root is 0), and errors   */
    /* are negative libfdt error codes.                                                           */
    namespace fdt {

        constexpr inline s32 ErrNotFound    = -1;  /* -FDT_ERR_NOTFOUND */
        constexpr inline s32 ErrBadOffset   = -4;  /* -FDT_ERR_BADOFFSET */
        constexpr inline s32 ErrBadPath     = -5;  /* -FDT_ERR_BADPATH */
        constexpr inline s32 ErrNoSpace     = -3;  /* -FDT_ERR_NOSPACE */
        constexpr inline s32 ErrBadValue    = -15; /* -FDT_ERR_BADVALUE */
        constexpr inline s32 ErrBadNCells   = -14; /* -FDT_ERR_BADNCELLS */

    }

    class DeviceTree {
        private:
            const u8 *m_blob;
            size_t m_size;
            const u8 *m_struct;
            size_t m_struct_size;
            const char *m_strings;
            size_t m_strings_size;
        public:
            constexpr DeviceTree() : m_blob(), m_size(), m_struct(), m_struct_size(), m_strings(), m_strings_size() { /* ... */ }

            /* blob points at the FDT header (magic 0xd00dfeed). */
            bool Initialize(const void *blob, size_t size);
            bool IsValid() const { return m_blob != nullptr; }

            s32 GetParent(s32 node) const;
            s32 GetFirstChild(s32 node) const;
            s32 GetNextSibling(s32 node) const;
            s32 GetSubnode(s32 parent, const char *name, size_t name_len) const;
            s32 GetNodeByPath(s32 start, const char *path) const;
            s32 FindCompatible(s32 start, const char *compatible) const;
            s32 FindPhandle(u32 phandle) const;

            /* Returns the node's name (with unit address); nullptr if node is not a node. */
            const char *GetName(s32 node) const;
            /* Writes the full path ("/" for the root). Returns the length, or a negative error. */
            s32 GetPath(s32 node, char *dst, size_t dst_size) const;

            const void *GetProperty(s32 node, const char *name, s32 *out_len) const;

            /* #address-cells / #size-cells that apply to node's reg property (from its parent). */
            s32 GetAddressCells(s32 node) const;
            s32 GetSizeCells(s32 node) const;
            s32 GetInterruptCells(s32 node) const;
        private:
            bool IsNode(s32 node) const;
            u32 ReadTag(s32 offset, s32 *out_next) const;
            s32 NextNode(s32 offset, s32 *depth) const;
            s32 GetCells(s32 node, const char *name, s32 default_value) const;
    };

}
