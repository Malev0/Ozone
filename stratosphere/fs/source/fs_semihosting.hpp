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

/* ARM semihosting (AArch64 "hlt #0xf000"), served by QEMU when started with              */
/* -semihosting-config enable=on,target=native,userspace=on. This is the research emulator's */
/* stand-in for the storage hardware: it lets FS read files on the host machine.           */
namespace ams::fs::emu::semihosting {

    enum Operation : u64 {
        Operation_Open   = 0x01,
        Operation_Close  = 0x02,
        Operation_Write0 = 0x04,
        Operation_Write  = 0x05,
        Operation_Read   = 0x06,
        Operation_Seek   = 0x0A,
        Operation_FLen   = 0x0C,
        Operation_Remove = 0x0E,
        Operation_Rename = 0x0F,

        /* QEMU's own additions for the SD card. */
        Operation_FTruncate = 0x100,
        Operation_MakeDir   = 0x101,
    };

    /* Open modes, as in fopen: 1 is "rb", 3 is "r+b", 5 is "wb". */
    constexpr inline u64 OpenMode_ReadBinary      = 1;
    constexpr inline u64 OpenMode_ReadWriteBinary = 3;
    constexpr inline u64 OpenMode_CreateBinary    = 5;

    ALWAYS_INLINE s64 Call(Operation op, const void *param) {
        register u64 x0 __asm__("x0") = op;
        register u64 x1 __asm__("x1") = reinterpret_cast<u64>(param);
        __asm__ __volatile__("hlt #0xf000" : "+r"(x0) : "r"(x1) : "memory");
        return static_cast<s64>(x0);
    }

    inline s64 Open(const char *path, u64 mode) {
        const u64 params[3] = { reinterpret_cast<u64>(path), mode, std::strlen(path) };
        return Call(Operation_Open, params);
    }

    inline void Close(s64 handle) {
        const u64 params[1] = { static_cast<u64>(handle) };
        Call(Operation_Close, params);
    }

    /* Returns the number of bytes not read. */
    inline s64 Read(s64 handle, void *dst, size_t size) {
        const u64 params[3] = { static_cast<u64>(handle), reinterpret_cast<u64>(dst), size };
        return Call(Operation_Read, params);
    }

    /* Returns the number of bytes not written. */
    inline s64 Write(s64 handle, const void *src, size_t size) {
        const u64 params[3] = { static_cast<u64>(handle), reinterpret_cast<u64>(src), size };
        return Call(Operation_Write, params);
    }

    inline bool Seek(s64 handle, s64 offset) {
        const u64 params[2] = { static_cast<u64>(handle), static_cast<u64>(offset) };
        return Call(Operation_Seek, params) == 0;
    }

    inline s64 GetLength(s64 handle) {
        const u64 params[1] = { static_cast<u64>(handle) };
        return Call(Operation_FLen, params);
    }

    inline bool SetLength(s64 handle, s64 size) {
        const u64 params[2] = { static_cast<u64>(handle), static_cast<u64>(size) };
        return Call(Operation_FTruncate, params) == 0;
    }

    inline bool MakeDirectory(const char *path) {
        const u64 params[2] = { reinterpret_cast<u64>(path), std::strlen(path) };
        return Call(Operation_MakeDir, params) == 0;
    }

    /* A file, or an empty directory. */
    inline bool Remove(const char *path) {
        const u64 params[2] = { reinterpret_cast<u64>(path), std::strlen(path) };
        return Call(Operation_Remove, params) == 0;
    }

    inline bool Rename(const char *from, const char *to) {
        const u64 params[4] = { reinterpret_cast<u64>(from), std::strlen(from), reinterpret_cast<u64>(to), std::strlen(to) };
        return Call(Operation_Rename, params) == 0;
    }

    inline void Print(const char *str) {
        Call(Operation_Write0, str);
    }

}
