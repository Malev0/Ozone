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

/* Switch 2 (T239) io pools, for the research emulator. The pcie module creates types 0 and 2. */
/* The console's device tree gives the controllers' config and ECAM windows but not their     */
/* memory apertures, so this extent is provisional: Tegra's 32-bit PCIe aperture, below DRAM. */
/* CreateIoRegion requests are logged by the debug kernel, so a request outside it shows up.  */
constexpr IoRegionExtents g_io_region_extents[4] = {
    { KPhysicalAddress(0x40000000), 1_GB }, /* PCIe C1 32-bit aperture (provisional) */
    { KPhysicalAddress(0x40000000), 1_GB }, /* PCIe C2: same provisional window until its real one is known */
    { KPhysicalAddress(0x40000000), 1_GB }, /* PCIe C3: likewise */
    { Null<KPhysicalAddress>, 0 },
};

constexpr bool IsValidIoPoolTypeImpl(ams::svc::IoPoolType pool_type) {
    return pool_type == ams::svc::IoPoolType_PcieC1 || pool_type == ams::svc::IoPoolType_PcieC2 || pool_type == ams::svc::IoPoolType_PcieC3;
}
