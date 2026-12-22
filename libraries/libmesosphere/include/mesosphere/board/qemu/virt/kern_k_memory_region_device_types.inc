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

/* All architectures must define NumBoardDeviceRegions. */
constexpr inline const auto NumBoardDeviceRegions = 2;
/* Tegra memory controller, broadcast channel: only EMEM_CFG, the DRAM size. */
constexpr inline const auto KMemoryRegionType_T239MemoryController = KMemoryRegionType_BoardDeviceBase.Derive(NumBoardDeviceRegions, 0);
/* Research emulator's DMA translation unit (QEMU t239-smmu). */
constexpr inline const auto KMemoryRegionType_T239Smmu = KMemoryRegionType_BoardDeviceBase.Derive(NumBoardDeviceRegions, 1).SetAttribute(KMemoryRegionAttr_NoUserMap);
