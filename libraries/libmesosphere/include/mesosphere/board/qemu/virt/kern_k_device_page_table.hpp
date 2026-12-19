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
#include <mesosphere/kern_common.hpp>
#include <mesosphere/kern_k_page_group.hpp>
#include <mesosphere/kern_k_memory_manager.hpp>
#include <mesosphere/kern_select_page_table.hpp>

namespace ams::kern::board::qemu::virt {

    using KDeviceVirtualAddress = u64;

    /* Device address spaces for the research emulator's T239 machine.                          */
    /*                                                                                         */
    /* The console's SMMU programming lives in Nintendo's kernel, which is not available, so    */
    /* the emulator offers a simple translation unit instead (QEMU "t239-smmu", paravirtual):   */
    /* one stream per svc::DeviceName, each pointing at the root of a page table the kernel     */
    /* builds. Tables are three levels of 512 64-bit entries over a 39-bit device address,     */
    /* 4 KiB pages only. Entry: bit 0 valid, bit 1 device may read, bit 2 device may write,    */
    /* bits 47:12 next table or page. Bit 3 marks heap pages the table holds a reference to.   */
    /*                                                                                         */
    /* Spaces, attachments and mappings follow the console's svc rules: one address space per  */
    /* device, attaching twice is Busy, detaching an unattached device is InvalidState.        */
    class KDevicePageTable {
        public:
            static constexpr s32    MaxDeviceNames         = 64;
            static constexpr size_t DeviceAddressBits      = 39;
            static constexpr u64    DeviceVirtualAddressMask = (u64(1) << DeviceAddressBits) - 1;
        private:
            u64 m_attached_device;
            u64 m_space_address;
            u64 m_space_size;
            KVirtualAddress m_root;
        public:
            constexpr KDevicePageTable() : m_attached_device(0), m_space_address(0), m_space_size(0), m_root(Null<KVirtualAddress>) { /* ... */ }

            Result Initialize(u64 space_address, u64 space_size);
            void Finalize();

            Result Attach(ams::svc::DeviceName device_name, u64 space_address, u64 space_size);
            Result Detach(ams::svc::DeviceName device_name);

            Result Map(KProcessPageTable *page_table, KProcessAddress process_address, size_t size, KDeviceVirtualAddress device_address, ams::svc::MemoryPermission device_perm, bool is_aligned, bool is_io);
            Result Unmap(KProcessPageTable *page_table, KProcessAddress process_address, size_t size, KDeviceVirtualAddress device_address);

            void Unmap(KDeviceVirtualAddress device_address, size_t size) {
                this->UnmapImpl(device_address, size);
            }
        private:
            Result MapPage(KPhysicalAddress phys_addr, KDeviceVirtualAddress address, bool read, bool write, bool heap);
            void UnmapImpl(KDeviceVirtualAddress address, size_t size);
            bool Compare(KProcessPageTable *page_table, KProcessAddress process_address, size_t size, KDeviceVirtualAddress device_address) const;
            u64 *GetEntry(KDeviceVirtualAddress address) const;
            void FreeTables(KVirtualAddress table, int level);
        public:
            static void Initialize();

            static ALWAYS_INLINE void Lock() { /* ... */ }
            static ALWAYS_INLINE void Unlock() { /* ... */ }
            static ALWAYS_INLINE void Sleep() { /* ... */ }
            static ALWAYS_INLINE void Wakeup() { /* ... */ }
    };

}
