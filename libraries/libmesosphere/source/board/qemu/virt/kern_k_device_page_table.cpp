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
#include <mesosphere.hpp>

namespace ams::kern::board::qemu::virt {

    namespace {

        /* Emulator translation unit registers (QEMU t239-smmu). */
        constexpr size_t SmmuRegId          = 0x000;
        constexpr size_t SmmuRegInvalidate  = 0x008;
        constexpr size_t SmmuRegStreamTable = 0x100;
        constexpr u32    SmmuId             = 0x54325331; /* "T2S1" */

        constexpr u64 EntryValid   = (1ul << 0);
        constexpr u64 EntryRead    = (1ul << 1);
        constexpr u64 EntryWrite   = (1ul << 2);
        constexpr u64 EntryHeap    = (1ul << 3);
        constexpr u64 EntryAddress = 0x0000FFFFFFFFF000ul;

        constexpr size_t EntriesPerTable = PageSize / sizeof(u64);
        constexpr int    NumLevels       = 3;

        constinit volatile u8 *g_smmu = nullptr;

        constexpr ALWAYS_INLINE size_t GetIndex(u64 address, int level) {
            return (address >> (12 + 9 * (NumLevels - 1 - level))) & (EntriesPerTable - 1);
        }

        ALWAYS_INLINE void WriteStream(s32 device, u64 value) {
            if (g_smmu != nullptr) {
                cpu::DataSynchronizationBarrierInnerShareable();
                *reinterpret_cast<volatile u64 *>(g_smmu + SmmuRegStreamTable + device * sizeof(u64)) = value;
                cpu::DataSynchronizationBarrierInnerShareable();
            }
        }

        /* Tell the translation unit which devices' tables changed (models that mirror them, such as the ADSP's bus). */
        ALWAYS_INLINE void InvalidateTranslations(u64 devices) {
            if (g_smmu != nullptr && devices != 0) {
                cpu::DataSynchronizationBarrierInnerShareable();
                *reinterpret_cast<volatile u64 *>(g_smmu + SmmuRegInvalidate) = devices;
                cpu::DataSynchronizationBarrierInnerShareable();
            }
        }

        ALWAYS_INLINE KVirtualAddress AllocateTable() {
            KPageTableManager &ptm = Kernel::GetSystemSystemResource().GetPageTableManager();
            const KVirtualAddress table = ptm.Allocate();
            if (table != Null<KVirtualAddress>) {
                std::memset(GetVoidPointer(table), 0, PageSize);
                ptm.Open(table, 1);
            }
            return table;
        }

        ALWAYS_INLINE void FreeTable(KVirtualAddress table) {
            KPageTableManager &ptm = Kernel::GetSystemSystemResource().GetPageTableManager();
            if (ptm.Close(table, 1)) {
                ptm.Free(table);
            }
        }

    }

    void KDevicePageTable::Initialize() {
        const KVirtualAddress smmu = KMemoryLayout::GetDeviceVirtualAddress(KMemoryRegionType_T239Smmu);
        volatile u8 *regs = GetPointer<volatile u8>(smmu);
        if (*reinterpret_cast<volatile u32 *>(regs + SmmuRegId) == SmmuId) {
            g_smmu = regs;
            for (s32 i = 0; i < MaxDeviceNames; ++i) {
                WriteStream(i, 0);
            }
        } else {
            MESOSPHERE_LOG("KDevicePageTable: no T239 translation unit; device DMA is not translated\n");
        }
    }

    Result KDevicePageTable::Initialize(u64 space_address, u64 space_size) {
        R_UNLESS(((space_address + space_size - 1) & ~DeviceVirtualAddressMask) == 0, svc::ResultInvalidCurrentMemory());

        m_root = AllocateTable();
        R_UNLESS(m_root != Null<KVirtualAddress>, svc::ResultOutOfMemory());

        m_attached_device = 0;
        m_space_address   = space_address;
        m_space_size      = space_size;
        R_SUCCEED();
    }

    void KDevicePageTable::Finalize() {
        /* Detach every device still attached. */
        for (s32 i = 0; i < MaxDeviceNames; ++i) {
            if (m_attached_device & (1ul << i)) {
                WriteStream(i, 0);
            }
        }
        m_attached_device = 0;

        /* Drop every mapping, then the tables. */
        if (m_root != Null<KVirtualAddress>) {
            this->UnmapImpl(m_space_address, m_space_size);
            this->FreeTables(m_root, 0);
            m_root = Null<KVirtualAddress>;
        }
    }

    void KDevicePageTable::FreeTables(KVirtualAddress table, int level) {
        if (level < NumLevels - 1) {
            u64 *entries = GetPointer<u64>(table);
            for (size_t i = 0; i < EntriesPerTable; ++i) {
                if (entries[i] & EntryValid) {
                    this->FreeTables(KMemoryLayout::GetLinearVirtualAddress(KPhysicalAddress(entries[i] & EntryAddress)), level + 1);
                    entries[i] = 0;
                }
            }
        }
        FreeTable(table);
    }

    Result KDevicePageTable::Attach(ams::svc::DeviceName device_name, u64 space_address, u64 space_size) {
        #if defined(MESOSPHERE_BUILD_FOR_DEBUGGING)
        /* Research emulator: record which device each driver attaches (the Switch 2's list is unknown). */
        MESOSPHERE_LOG("AttachDeviceAddressSpace(device %d, space %016lx+%lx) for %s\n", static_cast<int>(device_name), space_address, space_size, GetCurrentProcess().GetName());
        #else
        MESOSPHERE_UNUSED(space_address, space_size);
        #endif
        R_UNLESS(0 <= device_name && device_name < MaxDeviceNames, svc::ResultNotFound());
        R_UNLESS((m_attached_device & (1ul << device_name)) == 0, svc::ResultBusy());

        m_attached_device |= (1ul << device_name);
        WriteStream(device_name, GetInteger(KMemoryLayout::GetLinearPhysicalAddress(m_root)) | EntryValid);
        R_SUCCEED();
    }

    Result KDevicePageTable::Detach(ams::svc::DeviceName device_name) {
        R_UNLESS(0 <= device_name && device_name < MaxDeviceNames, svc::ResultNotFound());
        R_UNLESS((m_attached_device & (1ul << device_name)) != 0, svc::ResultInvalidState());

        m_attached_device &= ~(1ul << device_name);
        WriteStream(device_name, 0);
        R_SUCCEED();
    }

    u64 *KDevicePageTable::GetEntry(KDeviceVirtualAddress address) const {
        u64 *table = GetPointer<u64>(m_root);
        for (int level = 0; level < NumLevels - 1; ++level) {
            const u64 entry = table[GetIndex(address, level)];
            if ((entry & EntryValid) == 0) {
                return nullptr;
            }
            table = GetPointer<u64>(KMemoryLayout::GetLinearVirtualAddress(KPhysicalAddress(entry & EntryAddress)));
        }
        return std::addressof(table[GetIndex(address, NumLevels - 1)]);
    }

    Result KDevicePageTable::MapPage(KPhysicalAddress phys_addr, KDeviceVirtualAddress address, bool read, bool write, bool heap) {
        /* Walk, making tables as needed. */
        u64 *table = GetPointer<u64>(m_root);
        for (int level = 0; level < NumLevels - 1; ++level) {
            u64 &entry = table[GetIndex(address, level)];
            if ((entry & EntryValid) == 0) {
                const KVirtualAddress next = AllocateTable();
                R_UNLESS(next != Null<KVirtualAddress>, svc::ResultOutOfMemory());
                entry = GetInteger(KMemoryLayout::GetLinearPhysicalAddress(next)) | EntryValid;
            }
            table = GetPointer<u64>(KMemoryLayout::GetLinearVirtualAddress(KPhysicalAddress(entry & EntryAddress)));
        }

        /* The device range was checked free before mapping started. */
        u64 &pte = table[GetIndex(address, NumLevels - 1)];
        MESOSPHERE_ABORT_UNLESS((pte & EntryValid) == 0);

        if (heap) {
            Kernel::GetMemoryManager().Open(phys_addr, 1);
        }
        pte = (GetInteger(phys_addr) & EntryAddress) | EntryValid | (read ? EntryRead : 0) | (write ? EntryWrite : 0) | (heap ? EntryHeap : 0);
        R_SUCCEED();
    }

    void KDevicePageTable::UnmapImpl(KDeviceVirtualAddress address, size_t size) {
        KMemoryManager &mm = Kernel::GetMemoryManager();
        for (size_t offset = 0; offset < size; offset += PageSize) {
            if (u64 *pte = this->GetEntry(address + offset); pte != nullptr && (*pte & EntryValid)) {
                const u64 entry = *pte;
                *pte = 0;
                if (entry & EntryHeap) {
                    mm.Close(KPhysicalAddress(entry & EntryAddress), 1);
                }
            }
        }
        InvalidateTranslations(m_attached_device);
    }

    Result KDevicePageTable::Map(KProcessPageTable *page_table, KProcessAddress process_address, size_t size, KDeviceVirtualAddress device_address, ams::svc::MemoryPermission device_perm, bool is_aligned, bool is_io) {
        MESOSPHERE_UNUSED(is_io);
        R_UNLESS(device_address >= m_space_address && device_address + size <= m_space_address + m_space_size, svc::ResultInvalidCurrentMemory());

        /* The device range must be free. */
        for (size_t offset = 0; offset < size; offset += PageSize) {
            const u64 *pte = this->GetEntry(device_address + offset);
            R_UNLESS(pte == nullptr || (*pte & EntryValid) == 0, svc::ResultInvalidCurrentMemory());
        }

        /* Unmap what we mapped if we fail part way. */
        ON_RESULT_FAILURE { this->UnmapImpl(device_address, size); };

        const bool read  = (device_perm & ams::svc::MemoryPermission_Read)  != 0;
        const bool write = (device_perm & ams::svc::MemoryPermission_Write) != 0;

        size_t mapped = 0;
        while (mapped < size) {
            KPageTableBase::MemoryRange range;
            R_TRY(page_table->OpenMemoryRangeForMapDeviceAddressSpace(std::addressof(range), process_address + mapped, size - mapped, ConvertToKMemoryPermission(device_perm), is_aligned));
            ON_SCOPE_EXIT { range.Close(); };

            for (size_t offset = 0; offset < range.GetSize(); offset += PageSize) {
                R_TRY(this->MapPage(range.GetAddress() + offset, device_address + mapped + offset, read, write, range.IsHeap()));
            }
            mapped += range.GetSize();
        }

        InvalidateTranslations(m_attached_device);
        R_SUCCEED();
    }

    bool KDevicePageTable::Compare(KProcessPageTable *page_table, KProcessAddress process_address, size_t size, KDeviceVirtualAddress device_address) const {
        for (size_t offset = 0; offset < size; offset += PageSize) {
            const u64 *pte = this->GetEntry(device_address + offset);
            if (pte == nullptr || (*pte & EntryValid) == 0) {
                return false;
            }
            KPhysicalAddress phys;
            if (!page_table->GetPhysicalAddress(std::addressof(phys), process_address + offset) || (GetInteger(phys) & EntryAddress) != (*pte & EntryAddress)) {
                return false;
            }
        }
        return true;
    }

    Result KDevicePageTable::Unmap(KProcessPageTable *page_table, KProcessAddress process_address, size_t size, KDeviceVirtualAddress device_address) {
        R_UNLESS(device_address >= m_space_address && device_address + size <= m_space_address + m_space_size, svc::ResultInvalidCurrentMemory());
        R_UNLESS(this->Compare(page_table, process_address, size, device_address), svc::ResultInvalidCurrentMemory());

        this->UnmapImpl(device_address, size);
        R_SUCCEED();
    }

}
