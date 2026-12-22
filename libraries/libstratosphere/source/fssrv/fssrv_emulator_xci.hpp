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

/* The XCI card image layout. This header depends only on the C library, so it can be tested on  */
/* the host (utilities/ounce_xci_test.cpp).                                                     */
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace ams::fssrv::emu::xci {

    /* [STOCK] Card header and certificate layout (SwitchBrew, "XCI" and "Gamecard certificate"). */
    constexpr size_t PageSize                = 0x200;
    constexpr size_t MagicOffset             = 0x100;
    constexpr size_t SecureStartPageOffset   = 0x104;
    constexpr size_t FlagsOffset             = 0x10F;
    constexpr size_t RootAddressOffset       = 0x130;
    constexpr size_t RootHeaderSizeOffset    = 0x138;
    constexpr size_t RootHashOffset          = 0x140;
    constexpr size_t CardInfoOffset          = 0x190;
    constexpr size_t CardInfoSize            = 0x70;
    constexpr size_t HeaderSize              = 0x200;
    constexpr size_t CertificateOffset       = 0x7000;
    constexpr size_t CertificateSize         = 0x200;
    constexpr size_t DeviceIdOffset          = CertificateOffset + 0x110;
    constexpr size_t DeviceIdSize            = 0x10;
    constexpr size_t MinimumCardSize         = CertificateOffset + CertificateSize;
    constexpr size_t HashSize                = 0x20;

    /* [NOT STOCK] Some dump tools put a 0x1000-byte key area before the card's first byte. A card */
    /* has no such thing; it is skipped.                                                           */
    constexpr size_t KeyAreaSize             = 0x1000;
    constexpr size_t ProbeSize               = KeyAreaSize + HeaderSize;

    /* [NOT STOCK] A bound on the root partition's header, to reject damaged images. */
    constexpr uint64_t RootHeaderSizeMax     = 0x10000;

    struct Info {
        int64_t card_offset;      /* Offset of the card's first byte in the image. */
        int64_t card_size;        /* Bytes of the card present in the image.       */
        int64_t secure_offset;    /* The rest are relative to the card.            */
        int64_t root_offset;
        int64_t root_header_size;
        uint8_t root_hash[HashSize];
        uint8_t flags;
    };

    inline uint64_t LoadLittleEndian(const uint8_t *p, size_t size) {
        uint64_t value = 0;
        for (size_t i = 0; i < size; ++i) {
            value |= static_cast<uint64_t>(p[i]) << (8 * i);
        }
        return value;
    }

    /* [NOT STOCK] Finds where the card starts, from the first bytes of the image. */
    inline bool FindCardOffset(int64_t *out, const uint8_t *probe, size_t probe_size) {
        for (const size_t offset : { static_cast<size_t>(0), KeyAreaSize }) {
            if (probe_size >= offset + HeaderSize && std::memcmp(probe + offset + MagicOffset, "HEAD", 4) == 0) {
                *out = static_cast<int64_t>(offset);
                return true;
            }
        }
        return false;
    }

    /* [NOT STOCK] Reads the fields FS needs from the header and checks that they lie in the image. */
    /* The console's card controller authenticates the card; no signature is checked here.          */
    inline bool Parse(Info *out, const uint8_t *header, int64_t card_offset, int64_t image_size) {
        if (std::memcmp(header + MagicOffset, "HEAD", 4) != 0 || card_offset < 0 || image_size - card_offset < static_cast<int64_t>(MinimumCardSize)) {
            return false;
        }

        const uint64_t card_size   = static_cast<uint64_t>(image_size - card_offset);
        const uint64_t secure      = LoadLittleEndian(header + SecureStartPageOffset, 4) * PageSize;
        const uint64_t root        = LoadLittleEndian(header + RootAddressOffset, 8);
        const uint64_t root_header = LoadLittleEndian(header + RootHeaderSizeOffset, 8);

        if (secure < HeaderSize || secure >= card_size) {
            return false;
        }
        if (root < HeaderSize || root >= card_size || root_header < 0x10 || root_header > RootHeaderSizeMax || root_header > card_size - root) {
            return false;
        }

        out->card_offset      = card_offset;
        out->card_size        = static_cast<int64_t>(card_size);
        out->secure_offset    = static_cast<int64_t>(secure);
        out->root_offset      = static_cast<int64_t>(root);
        out->root_header_size = static_cast<int64_t>(root_header);
        std::memcpy(out->root_hash, header + RootHashOffset, HashSize);
        out->flags            = header[FlagsOffset];
        return true;
    }

    /* Device operator operation 7's 0x70 bytes. */
    /* [STOCK] ns (0x1a1e00, 0x1a2500, 0x1a2eb0) reads the update partition's version at 0x50 and */
    /* id at 0x58, the compatibility type at 0x60 and the card attribute flags at 0x64.           */
    /* [NOT STOCK] A console takes these from the card info, which is encrypted with the XCI      */
    /* header key. We lack that key, so version, id and compatibility type are zero (ns skips the */
    /* update check for id 0; type 0 is "normal"). The rest of the 0x70 bytes is unknown: zero.   */
    inline void MakeCardProperties(uint8_t *out, uint8_t flags) {
        std::memset(out, 0, CardInfoSize);
        out[0x64] = flags;
    }

    /* [NOT STOCK] A console returns the header with the card info (0x190-0x1FF) decrypted. We cannot */
    /* decrypt it, and ns reads fields in it, so it is returned as zeros rather than ciphertext. The  */
    /* image itself is not changed.                                                                   */
    inline void HideEncryptedCardInfo(uint8_t *header) {
        std::memset(header + CardInfoOffset, 0, CardInfoSize);
    }

}
