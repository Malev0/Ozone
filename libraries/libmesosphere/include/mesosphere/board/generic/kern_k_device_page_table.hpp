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

namespace ams::kern::board::generic {

    using KDeviceVirtualAddress = u64;

    /* Device address spaces for boards without a modelled IOMMU (the research emulator's T239 */
    /* runs on QEMU virt, which has no SMMU). Spaces, attachments and mappings follow the       */
    /* console's rules (one address space per device; attaching a device twice is Busy;        */
    /* detaching an unattached device is InvalidState), but nothing is translated: no emulated  */
    /* device performs DMA yet. TODO(T239): model the SMMU once DMA-capable devices exist.     */
    class KDevicePageTable {
        private:
            static constexpr s32 MaxDeviceNames = 64;
        private:
            u64 m_attached_device;
            u64 m_space_address;
            u64 m_space_size;
        public:
            constexpr KDevicePageTable() : m_attached_device(0), m_space_address(0), m_space_size(0) { /* ... */ }

            Result ALWAYS_INLINE Initialize(u64 space_address, u64 space_size) {
                m_attached_device = 0;
                m_space_address   = space_address;
                m_space_size      = space_size;
                R_SUCCEED();
            }

            void ALWAYS_INLINE Finalize() {
                m_attached_device = 0;
            }

            Result ALWAYS_INLINE Attach(ams::svc::DeviceName device_name, u64 space_address, u64 space_size) {
                MESOSPHERE_UNUSED(space_address, space_size);
                #if defined(MESOSPHERE_BUILD_FOR_DEBUGGING)
                /* Research emulator: record which device each driver attaches (the Switch 2's list is unknown). */
                MESOSPHERE_LOG("AttachDeviceAddressSpace(device %d, space %016lx+%lx)\n", static_cast<int>(device_name), space_address, space_size);
                #endif
                R_UNLESS(0 <= device_name && device_name < MaxDeviceNames, ams::kern::svc::ResultNotFound());
                R_UNLESS((m_attached_device & (1ul << device_name)) == 0, ams::kern::svc::ResultBusy());
                m_attached_device |= (1ul << device_name);
                R_SUCCEED();
            }

            Result ALWAYS_INLINE Detach(ams::svc::DeviceName device_name) {
                R_UNLESS(0 <= device_name && device_name < MaxDeviceNames, ams::kern::svc::ResultNotFound());
                R_UNLESS((m_attached_device & (1ul << device_name)) != 0, ams::kern::svc::ResultInvalidState());
                m_attached_device &= ~(1ul << device_name);
                R_SUCCEED();
            }

            Result ALWAYS_INLINE Map(KProcessPageTable *page_table, KProcessAddress process_address, size_t size, KDeviceVirtualAddress device_address, ams::svc::MemoryPermission device_perm, bool is_aligned, bool is_io) {
                MESOSPHERE_UNUSED(page_table, process_address, device_perm, is_aligned, is_io);
                R_UNLESS(device_address >= m_space_address && device_address + size <= m_space_address + m_space_size, ams::kern::svc::ResultInvalidCurrentMemory());
                R_SUCCEED();
            }

            Result ALWAYS_INLINE Unmap(KProcessPageTable *page_table, KProcessAddress process_address, size_t size, KDeviceVirtualAddress device_address) {
                MESOSPHERE_UNUSED(page_table, process_address);
                R_UNLESS(device_address >= m_space_address && device_address + size <= m_space_address + m_space_size, ams::kern::svc::ResultInvalidCurrentMemory());
                R_SUCCEED();
            }

            void ALWAYS_INLINE Unmap(KDeviceVirtualAddress device_address, size_t size) {
                MESOSPHERE_UNUSED(device_address, size);
            }
        public:
            static ALWAYS_INLINE void Initialize() { /* ... */ }

            static ALWAYS_INLINE void Lock() { /* ... */ }
            static ALWAYS_INLINE void Unlock() { /* ... */ }
            static ALWAYS_INLINE void Sleep() { /* ... */ }
            static ALWAYS_INLINE void Wakeup() { /* ... */ }
    };

}