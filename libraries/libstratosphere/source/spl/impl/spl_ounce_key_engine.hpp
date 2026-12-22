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

/* The emulated secure monitor's key engine (see the .cpp). Key slots are the virtual slots     */
/* AesKeySlotMin..AesKeySlotMax of spl::impl.                                                    */
namespace ams::spl::impl::ounce {

    /* True when the host key file was read and holds master keys. */
    bool AreKeysAvailable();

    Result GenerateAesKek(AccessKey *out, const KeySource &source, u32 generation, u32 option);
    Result LoadAesKey(s32 keyslot, const AccessKey &access_key, const KeySource &source);
    Result GenerateAesKey(AesKey *out, const AccessKey &access_key, const KeySource &source);
    Result DecryptAesKey(AesKey *out, const KeySource &source, u32 generation, u32 option);
    Result ComputeCtr(void *dst, size_t dst_size, s32 keyslot, const void *src, size_t src_size, const IvCtr &iv_ctr);
    Result ComputeCmac(Cmac *out, s32 keyslot, const void *data, size_t size);
    Result LoadPreparedAesKey(s32 keyslot, const AccessKey &access_key);
    Result PrepareCommonEsTitleKey(AccessKey *out, const KeySource &source, u32 generation);
    void ClearSlot(s32 keyslot);

}
