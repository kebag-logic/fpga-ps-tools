// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// store_layout.h: the layout for saved_state.h from the store's own headers. For
// the one source file that opens both; it needs the store's generated shape.

#ifndef STORE_LAYOUT_H
#define STORE_LAYOUT_H

#include <stddef.h>

#include "nvm_klj2.h"
#include "nvm_store.h"
#include "report.h"
#include "saved_state.h"
#include "state_file.h"

_Static_assert(MILAN_NVM_ERASE_TIMEOUT_MS == SAVED_STATE_LIMIT_MS && MILAN_NVM_PROGRAM_TIMEOUT_MS == SAVED_STATE_LIMIT_MS,
	       "the store does not wait as long as a disk may need");
_Static_assert(NVM_SLOT_BYTES > 0u && NVM_SLOT_BYTES % NVM_ERASE_BLOCK == 0u, "a slot is not whole erase blocks");
_Static_assert(NVM_JOURNAL_SIZE % STATE_FILE_ALIGN == 0u, "the journal is not whole pages of the file");

// NULL, or the refusal: the store's files were built with another shape than
// this one. The port would then sync at the wrong page, and a save would not
// be on the disk when the store says so.
static inline const char *store_layout(struct saved_state_layout *layout)
{
	uint8_t head[NVM_KLJ_HDR];

	nvm_klj2_header(head, 0);
	const uint32_t container_bytes = nvm_rd32le(head + 16);	// IMG_LEN, as the store writes it
	if (container_bytes != NVM_IMG_LEN)
		return refusal("saved state: the store saves %u bytes, the port was built for %u", (unsigned)container_bytes,
			       (unsigned)NVM_IMG_LEN);
	*layout = (struct saved_state_layout){
		.journal = NVM_JOURNAL_OFFSET,
		.journal_bytes = NVM_JOURNAL_SIZE,
		.slot_bytes = NVM_SLOT_BYTES,
		.container_bytes = NVM_IMG_LEN,
		.page_bytes = NVM_FLASH_PAGE,
		.block_bytes = NVM_ERASE_BLOCK,
	};
	return NULL;
}

#endif
