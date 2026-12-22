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
#include <stratosphere/fssrv/fssrv_emulator_content_source.hpp>
#include "fssrv_emulator_event_notifier.hpp"
#include "fssrv_emulator_game_card.hpp"
#include "fssrv_emulator_xci.hpp"

namespace ams::fssrv::emu {

    namespace {

        /* [NOT STOCK] Logging. */
        void Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
        void Log(const char *fmt, ...) {
            char buf[0xC0];
            std::va_list vl;
            va_start(vl, fmt);
            const int len = util::TVSNPrintf(buf, sizeof(buf), fmt, vl);
            va_end(vl);
            static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
        }

        /* [NOT STOCK] The card, read from the image file; a console reads it through the card ASIC. */
        /* Eject closes the file, so storages that outlive the card fail and the host may replace it. */
        class GameCardImage final : public fs::IStorage, public fs::impl::Newable {
            private:
                std::unique_ptr<fs::fsa::IFile> m_file;
                s64 m_size;
                os::SdkMutex m_mutex;
            public:
                GameCardImage(std::unique_ptr<fs::fsa::IFile> file, s64 size) : m_file(std::move(file)), m_size(size), m_mutex() { /* ... */ }

                void Close() {
                    std::scoped_lock lk(m_mutex);
                    m_file.reset();
                }

                virtual Result Read(s64 offset, void *buffer, size_t size) override {
                    std::scoped_lock lk(m_mutex);
                    R_UNLESS(m_file != nullptr, fs::ResultGameCardNotInserted());
                    R_SUCCEED_IF(size == 0);
                    R_TRY(fs::IStorage::CheckAccessRange(offset, size, m_size));

                    size_t read_size = 0;
                    R_TRY(m_file->Read(std::addressof(read_size), offset, buffer, size, fs::ReadOption()));
                    R_UNLESS(read_size == size, fs::ResultOutOfRange());
                    R_SUCCEED();
                }

                virtual Result GetSize(s64 *out) override {
                    *out = m_size;
                    R_SUCCEED();
                }

                virtual Result Flush() override {
                    R_SUCCEED();
                }

                /* [STOCK] Card storages are read-only. */
                virtual Result Write(s64 offset, const void *buffer, size_t size) override {
                    AMS_UNUSED(offset, buffer, size);
                    R_THROW(fs::ResultUnsupportedWriteForReadOnlyGameCardStorage());
                }

                virtual Result SetSize(s64 size) override {
                    AMS_UNUSED(size);
                    R_THROW(fs::ResultUnsupportedSetSizeForReadOnlyGameCardStorage());
                }

                virtual Result OperateRange(void *dst, size_t dst_size, fs::OperationId op_id, s64 offset, s64 size, const void *src, size_t src_size) override {
                    AMS_UNUSED(dst, dst_size, offset, size, src, src_size);
                    R_SUCCEED_IF(op_id == fs::OperationId::Invalidate);
                    R_THROW(fs::ResultUnsupportedOperateRangeForReadOnlyGameCardStorage());
                }
        };

        /* [NOT STOCK] Our allocator for the partition headers; FS's own is unknown. */
        class PartitionMetaAllocator final : public MemoryResource {
            private:
                virtual void *AllocateImpl(size_t size, size_t alignment) override {
                    AMS_UNUSED(alignment);
                    return ::ams::fs::impl::Allocate(size);
                }

                virtual void DeallocateImpl(void *buffer, size_t size, size_t alignment) override {
                    AMS_UNUSED(alignment);
                    ::ams::fs::impl::Deallocate(buffer, size);
                }

                virtual bool IsEqualImpl(const MemoryResource &rhs) const override {
                    return this == std::addressof(rhs);
                }
        };

        constinit PartitionMetaAllocator g_partition_meta_allocator;

        /* [NOT STOCK] A bound on how much is read to check a partition, to reject damaged images. */
        constexpr s64 HashTargetSizeMax = 16_MB;

        /* The two areas of a card, which are also the raw partitions of fsp-srv 30. */
        enum class Area : u32 {
            Normal = 0,
            Secure = 1,
        };

        /* [NOT STOCK] Our model of the slot. A handle counts insertions and mode switches. */
        struct Slot {
            os::SdkMutex mutex;
            std::shared_ptr<GameCardImage> image;
            xci::Info info;
            u32 handle;
            u32 first_handle;
            Area mode;
            bool rejected;
        };

        constinit Slot g_slot = {};

        /* The HFS0 at [offset, offset + size) of the card, checked against the hash its parent records. */
        struct Hfs0 {
            std::shared_ptr<fs::IStorage> storage;
            std::unique_ptr<fssystem::Sha256PartitionFileSystemMeta> meta;
        };

        /* [STOCK] SHA-256 of the partition's first bytes against the recorded hash. */
        Result CheckHash(fs::IStorage *storage, s64 size, const void *hash) {
            crypto::Sha256Generator generator;
            generator.Initialize();

            u8 buffer[0x200];
            for (s64 offset = 0; offset < size; offset += sizeof(buffer)) {
                const size_t cur = std::min<s64>(sizeof(buffer), size - offset);
                R_TRY(storage->Read(offset, buffer, cur));
                generator.Update(buffer, cur);
            }

            u8 calculated[xci::HashSize];
            generator.GetHash(calculated, sizeof(calculated));
            R_UNLESS(crypto::IsSameBytes(calculated, hash, sizeof(calculated)), fs::ResultSha256PartitionHashVerificationFailed());
            R_SUCCEED();
        }

        Result OpenHfs0(Hfs0 *out, std::shared_ptr<fs::IStorage> base, s64 offset, s64 size, const void *hash, s64 hash_target_size) {
            out->storage = fssystem::AllocateShared<fs::SubStorage>(std::move(base), offset, size);
            R_UNLESS(out->storage != nullptr, fs::ResultAllocationMemoryFailedInGameCardA());

            /* [STOCK] The parent records a hash of the partition's first bytes: its header, or for the */
            /* logo partition all of it (SwitchBrew, "HFS0"; seen on a dump of a retail card).          */
            R_UNLESS(0 < hash_target_size && hash_target_size <= size && hash_target_size <= HashTargetSizeMax, fs::ResultInvalidSha256PartitionHashTarget());
            R_TRY(CheckHash(out->storage.get(), hash_target_size, hash));

            out->meta = std::make_unique<fssystem::Sha256PartitionFileSystemMeta>();
            R_UNLESS(out->meta != nullptr, fs::ResultAllocationMemoryFailedInGameCardA());
            R_RETURN(out->meta->Initialize(out->storage.get(), std::addressof(g_partition_meta_allocator)));
        }

        /* [STOCK] The header gives the root partition's place, size and hash. */
        Result OpenRootHfs0(Hfs0 *out, const std::shared_ptr<GameCardImage> &image, const xci::Info &info) {
            R_RETURN(OpenHfs0(out, image, info.card_offset + info.root_offset, info.card_size - info.root_offset, info.root_hash, info.root_header_size));
        }

        /* [STOCK] The card's partitions are HFS0s inside the root HFS0 the header points to. */
        Result OpenPartition(std::shared_ptr<fs::fsa::IFileSystem> *out, const std::shared_ptr<GameCardImage> &image, const xci::Info &info, u32 partition) {
            constexpr const char * const PartitionNames[] = { "update", "normal", "secure", "logo" };
            R_UNLESS(partition < util::size(PartitionNames), fs::ResultInvalidArgument());

            Hfs0 root;
            R_TRY(OpenRootHfs0(std::addressof(root), image, info));

            const s32 index = root.meta->GetEntryIndex(PartitionNames[partition]);
            R_UNLESS(index >= 0, fs::ResultPartitionNotFound());
            const auto *entry = root.meta->GetEntry(index);
            R_UNLESS(entry != nullptr, fs::ResultPartitionNotFound());
            R_UNLESS(entry->hash_target_offset == 0, fs::ResultInvalidSha256PartitionHashTarget());

            /* The child lies in the root's data, which follows the root's header. */
            const s64 data_start = root.meta->GetMetaDataSize();
            const s64 available  = info.card_size - info.root_offset - data_start;
            R_UNLESS(entry->offset <= static_cast<u64>(available) && entry->size <= static_cast<u64>(available) - entry->offset, fs::ResultInvalidSize());

            Hfs0 child;
            R_TRY(OpenHfs0(std::addressof(child), image, info.card_offset + info.root_offset + data_start + entry->offset, entry->size, entry->hash, entry->hash_target_size));

            auto fs = fssystem::AllocateShared<fssystem::Sha256PartitionFileSystem>();
            R_UNLESS(fs != nullptr, fs::ResultAllocationMemoryFailedInGameCardFileSystemCreatorA());
            R_TRY(fs->Initialize(std::move(child.meta), std::move(child.storage)));
            *out = std::move(fs);
            R_SUCCEED();
        }

        /* Opens and checks the image. The slot's mutex is held. */
        Result Insert(std::unique_ptr<fs::fsa::IFile> file) {
            s64 image_size = 0;
            R_TRY(file->GetSize(std::addressof(image_size)));
            R_UNLESS(image_size >= static_cast<s64>(xci::ProbeSize), fs::ResultGameCardInvalidCardHeader());

            auto image = fssystem::AllocateShared<GameCardImage>(std::move(file), image_size);
            R_UNLESS(image != nullptr, fs::ResultAllocationMemoryFailedInGameCardB());

            static u8 s_probe[xci::ProbeSize];
            R_TRY(image->Read(0, s_probe, sizeof(s_probe)));

            s64 card_offset = 0;
            R_UNLESS(xci::FindCardOffset(std::addressof(card_offset), s_probe, sizeof(s_probe)), fs::ResultGameCardInvalidCardHeader());

            xci::Info info = {};
            R_UNLESS(xci::Parse(std::addressof(info), s_probe + card_offset, card_offset, image_size), fs::ResultGameCardInvalidCardHeader());

            /* [NOT STOCK] Check the root partition now, so that a damaged image is not inserted. */
            Hfs0 root;
            R_TRY(OpenRootHfs0(std::addressof(root), image, info));

            /* [NOT STOCK] A console returned handle 2 for a freshly inserted card, taken to be one  */
            /* for the insertion and one for FS's switch to secure mode. Later cards count on.       */
            g_slot.first_handle = g_slot.handle + 1;
            g_slot.handle      += 2;
            g_slot.mode         = Area::Secure;
            g_slot.info         = info;
            g_slot.image        = std::move(image);
            R_SUCCEED();
        }

        /* [STOCK] The detection and awaken-ready notifiers (fsp-srv 501, 503) report card changes. */
        /* [NOT STOCK] Which of the two real FS signals at removal is unknown; both are signalled.   */
        void SignalCardChange() {
            SignalEventNotifiers(EventNotifierKind::GameCardDetection);
            SignalEventNotifiers(EventNotifierKind::GameCardAwakenReady);
        }

        /* [STOCK] Result 0x170e02 with no card in. */
        Result CheckInserted() {
            R_UNLESS(g_slot.image != nullptr, fs::ResultGameCardNotInserted());
            R_SUCCEED();
        }

        /* [STOCK] 0x172002 for the normal area, 0x172202 for the secure area. */
        Result StaleHandle(Area area) {
            if (area == Area::Normal) {
                R_THROW(fs::ResultGameCardStaleHandleForNormalArea());
            }
            R_THROW(fs::ResultGameCardStaleHandleForSecureArea());
        }

        /* [NOT STOCK] A read of the image on behalf of a device operation. */
        Result ReadCard(void *dst, size_t dst_size, size_t *out_size, s64 offset, size_t size) {
            R_TRY(CheckInserted());
            R_UNLESS(dst_size >= size, fs::ResultInvalidSize());
            R_TRY(g_slot.image->Read(g_slot.info.card_offset + offset, dst, size));
            *out_size = size;
            R_SUCCEED();
        }

    }

    void UpdateGameCardSlot() {
        auto *source = GetContentSource();
        if (source == nullptr) {
            return;
        }

        std::scoped_lock lk(g_slot.mutex);

        /* [NOT STOCK] Eject is a marker file beside the image: the host cannot remove an open file. */
        if (source->IsGameCardEjectRequested()) {
            g_slot.rejected = false;
            if (g_slot.image != nullptr) {
                g_slot.image->Close();
                g_slot.image.reset();
                Log("[fs] game card ejected\n");
                SignalCardChange();
            }
            return;
        }

        if (g_slot.image != nullptr) {
            return;
        }

        std::unique_ptr<fs::fsa::IFile> file;
        if (R_FAILED(source->OpenGameCardImage(std::addressof(file)))) {
            g_slot.rejected = false;
            return;
        }

        /* A bad image is reported once, and tried again after an eject or once it has gone. */
        if (g_slot.rejected) {
            return;
        }

        if (const Result result = Insert(std::move(file)); R_FAILED(result)) {
            g_slot.rejected = true;
            Log("[fs] game card image rejected (not an XCI dump, or damaged): 0x%08x\n", result.GetValue());
            return;
        }

        Log("[fs] game card inserted, handle %u\n", g_slot.handle);
        Log("[fs] game card info is not decrypted: the XCI header key is not available\n");
        SignalCardChange();
    }

    /* [STOCK] Whether a card is in. */
    bool IsGameCardSlotInserted() {
        std::scoped_lock lk(g_slot.mutex);
        return g_slot.image != nullptr;
    }

    /* [STOCK] Getting the handle does not change the card's mode. */
    Result GetGameCardSlotHandle(u32 *out) {
        std::scoped_lock lk(g_slot.mutex);
        R_TRY(CheckInserted());
        *out = g_slot.handle;
        R_SUCCEED();
    }

    /* [STOCK] Only the current handle is valid. */
    bool IsGameCardSlotHandleValid(u32 handle) {
        std::scoped_lock lk(g_slot.mutex);
        return g_slot.image != nullptr && handle == g_slot.handle;
    }

    /* [NOT STOCK] Guess: operation 3 is the device id in the card certificate (ns asks for 0x10 */
    /* bytes at 0x1a43e0 and names no card).                                                     */
    Result ReadGameCardDeviceId(void *dst, size_t size, size_t *out_size) {
        std::scoped_lock lk(g_slot.mutex);
        R_RETURN(ReadCard(dst, size, out_size, xci::DeviceIdOffset, xci::DeviceIdSize));
    }

    /* [NOT STOCK] Guess: operation 5 is the card certificate (ns gives 0x400 bytes and takes a */
    /* size, 0x1a38a0). This is the 0x200-byte certificate of the older card format.             */
    Result ReadGameCardCertificate(void *dst, size_t size, size_t *out_size) {
        std::scoped_lock lk(g_slot.mutex);
        R_RETURN(ReadCard(dst, size, out_size, xci::CertificateOffset, xci::CertificateSize));
    }

    /* [NOT STOCK] See xci::MakeCardProperties. */
    Result ReadGameCardProperties(void *dst, size_t size, size_t *out_size) {
        std::scoped_lock lk(g_slot.mutex);
        R_TRY(CheckInserted());
        R_UNLESS(size >= GameCardPropertiesSize, fs::ResultInvalidSize());
        static_assert(GameCardPropertiesSize == xci::CardInfoSize);
        xci::MakeCardProperties(static_cast<u8 *>(dst), g_slot.info.flags);
        *out_size = GameCardPropertiesSize;
        R_SUCCEED();
    }

    /* [STOCK] ns reads the header's signature and fields from operation 8 (0x1a32c0, 0x1a1e00). */
    /* [NOT STOCK] What follows the 0x200-byte header is taken from the image as it is.          */
    Result ReadGameCardHeaderArea(void *dst, size_t size, size_t *out_size) {
        std::scoped_lock lk(g_slot.mutex);
        R_TRY(ReadCard(dst, size, out_size, 0, GameCardHeaderAreaSize));
        xci::HideEncryptedCardInfo(static_cast<u8 *>(dst));
        R_SUCCEED();
    }

    Result OpenGameCardSlotStorage(std::shared_ptr<fs::IStorage> *out, u32 handle, u32 partition) {
        std::scoped_lock lk(g_slot.mutex);
        R_TRY(CheckInserted());
        R_UNLESS(partition <= static_cast<u32>(Area::Secure), fs::ResultInvalidArgument());

        /* [STOCK] An old handle fails, with a result by area. */
        const Area area = static_cast<Area>(partition);
        if (handle != g_slot.handle) {
            R_RETURN(StaleHandle(area));
        }

        /* [STOCK] Opening an area the card is not in the mode for switches it, giving a new handle. */
        if (g_slot.mode != area) {
            g_slot.mode = area;
            ++g_slot.handle;
            Log("[fs] game card switched to %s mode, handle %u\n", area == Area::Secure ? "secure" : "normal", g_slot.handle);
        }

        /* [STOCK] Normal is the card up to the secure area's start page and secure is the rest, as    */
        /* dump tools read them. [NOT STOCK] The secure area ends where the image does.                */
        const s64 offset = (area == Area::Secure) ? g_slot.info.secure_offset : 0;
        const s64 size   = (area == Area::Secure) ? g_slot.info.card_size - g_slot.info.secure_offset : g_slot.info.secure_offset;

        std::shared_ptr<fs::IStorage> base = g_slot.image;
        auto storage = fssystem::AllocateShared<fs::SubStorage>(std::move(base), g_slot.info.card_offset + offset, size);
        R_UNLESS(storage != nullptr, fs::ResultAllocationMemoryFailedInGameCardA());
        *out = std::move(storage);
        R_SUCCEED();
    }

    Result OpenGameCardSlotFileSystem(std::shared_ptr<fs::fsa::IFileSystem> *out, u32 handle, u32 partition) {
        std::scoped_lock lk(g_slot.mutex);
        R_TRY(CheckInserted());

        /* [NOT STOCK] Guess: an old handle fails as for raw storage (secure partition: secure area), */
        /* and a file system open does not switch the card's mode.                                    */
        if (handle != g_slot.handle) {
            R_RETURN(StaleHandle(partition == static_cast<u32>(fs::GameCardPartition::Secure) ? Area::Secure : Area::Normal));
        }
        R_RETURN(OpenPartition(out, g_slot.image, g_slot.info, partition));
    }

    Result OpenGameCardSlotFileSystemForPath(std::shared_ptr<fs::fsa::IFileSystem> *out, u32 handle, u32 partition) {
        std::scoped_lock lk(g_slot.mutex);
        R_TRY(CheckInserted());

        /* [NOT STOCK] Guess: a path stays good across mode switches until the card is removed, as  */
        /* content locations recorded at insertion must keep working.                               */
        R_UNLESS(g_slot.first_handle <= handle && handle <= g_slot.handle, fs::ResultGameCardInvalidHandle());
        R_RETURN(OpenPartition(out, g_slot.image, g_slot.info, partition));
    }

}
