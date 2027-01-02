// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// saved_state.h: the flash port of the control firmware's saved-state store
// (nvm_flash.h) on a file (CHI-L04). No call waits for the disk but open and close.

#ifndef SAVED_STATE_H
#define SAVED_STATE_H

#include <stdint.h>

#include "nvm_flash.h"

// How long the store waits for an erase and for a page: the values of
// MILAN_NVM_ERASE_TIMEOUT_MS and MILAN_NVM_PROGRAM_TIMEOUT_MS in our build.
// A flash chip's 50 ms for a page are too short for a disk, which may hold a
// write or a sync for seconds: the store would count a save as failed that
// succeeds, and in the end give the change up. A long limit costs nothing, the
// loop never waits for the disk. store_layout.h holds the store to it.
#define SAVED_STATE_LIMIT_MS 30000u

// Where the store puts what, in bytes. store_layout.h takes it from the store.
struct saved_state_layout {
	uint32_t journal;	// its address
	uint32_t journal_bytes;
	uint32_t slot_bytes;
	uint32_t container_bytes;	// what a save writes to a slot, from its start
	uint32_t page_bytes;
	uint32_t block_bytes;
};

struct saved_state_counts {
	uint32_t syncs, failures;	// saves that the disk has; writes that failed
	uint32_t longest_sync_us;	// from the program of a container's last page until the disk has shown the save
};

// Opens the file, or makes it, and starts the thread that writes it. `path`
// must stay. NULL, or the refusal: then there is no port.
const char *saved_state_open(const char *path, const struct saved_state_layout *of_the_store,
			     const struct nvm_flash **port);
struct saved_state_counts saved_state_counts(void);
// Waits for a write that runs.
void saved_state_close(void);

#endif
