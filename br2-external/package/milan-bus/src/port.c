// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// port.c: where the window's blocks lie on the ARM's bus (ZYNQ_ARM_HOST.md).

#include "port.h"

#include "chi_contract.h"

#define WINDOW_BASE 0x90000000u

const struct block_place block_places[BLOCKS] = {
	[BLOCK_CSR] = { "csr", WINDOW_BASE + CHI_BLK_CSR_OFFSET, CHI_BLK_CSR_BYTES },
	[BLOCK_MBX] = { "mbx", WINDOW_BASE + CHI_BLK_MBX_OFFSET, CHI_BLK_MBX_BYTES },
	[BLOCK_CHI] = { "chi", WINDOW_BASE + CHI_BLK_CHI_OFFSET, CHI_BLK_CHI_BYTES },
};
