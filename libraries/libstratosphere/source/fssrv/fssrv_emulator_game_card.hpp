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

/* [NOT STOCK] The game card slot of the research emulator: a host image in place of the slot and */
/* card. The behaviour of each function is marked at its definition.                              */
namespace ams::fssrv::emu {

    /* [STOCK] Size of the outputs ns asks for (23.0.1: 0x1a1e00, 0x1a38a0, 0x1a43e0). */
    constexpr size_t GameCardPropertiesSize   = 0x70;
    constexpr size_t GameCardHeaderAreaSize   = 0x600;

    bool IsGameCardSlotInserted();

    /* The inserted card's handle. */
    Result GetGameCardSlotHandle(u32 *out);

    /* Whether the handle is the current one of an inserted card. */
    bool IsGameCardSlotHandleValid(u32 handle);

    /* Reads of the inserted card for the device operator. */
    Result ReadGameCardDeviceId(void *dst, size_t size, size_t *out_size);
    Result ReadGameCardCertificate(void *dst, size_t size, size_t *out_size);
    Result ReadGameCardProperties(void *dst, size_t size, size_t *out_size);
    Result ReadGameCardHeaderArea(void *dst, size_t size, size_t *out_size);

    /* fsp-srv 30: a raw area (0 normal, 1 secure). */
    Result OpenGameCardSlotStorage(std::shared_ptr<fs::IStorage> *out, u32 handle, u32 partition);

    /* fsp-srv 31: a partition (0 update, 1 normal, 2 secure, 3 logo). */
    Result OpenGameCardSlotFileSystem(std::shared_ptr<fs::fsa::IFileSystem> *out, u32 handle, u32 partition);

    /* The same for an "@Gc" path, which names the handle it was mounted with. */
    Result OpenGameCardSlotFileSystemForPath(std::shared_ptr<fs::fsa::IFileSystem> *out, u32 handle, u32 partition);

}
