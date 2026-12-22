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
#include <vapours.hpp>
#include <stratosphere/sf.hpp>

/* Has no commands: transferring the application's saves is not allowed while the object exists. */
#define AMS_FSSRV_I_SAVE_DATA_TRANSFER_PROHIBITER_INTERFACE_INFO(C, H)

AMS_SF_DEFINE_INTERFACE(ams::fssrv::sf, ISaveDataTransferProhibiter, AMS_FSSRV_I_SAVE_DATA_TRANSFER_PROHIBITER_INTERFACE_INFO, 0x5B0E27D1)
