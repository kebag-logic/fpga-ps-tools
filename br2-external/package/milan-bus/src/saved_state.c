// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// saved_state.c: the store's flash port on a file.
//
// One sync for each save, behind the container's last page. Before it, the slot
// that is being written may hold any mix, and its CRC-32 refuses that; the other
// slot is not touched. So a store that saves without writing a whole container
// needs another rule in ends_a_save.

#include "saved_state.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "report.h"
#include "state_file.h"
#include "state_writer.h"

static struct saved_state_layout at;
static uint8_t *image;		// the journal: as the disk had it at the start, and every write since
static int file;

static bool in_journal(uint32_t address, uint32_t bytes)
{
	return address >= at.journal && bytes <= at.journal_bytes && address - at.journal <= at.journal_bytes - bytes;
}

static bool ends_a_save(uint32_t offset, uint32_t bytes)
{
	const uint32_t in_slot = offset % at.slot_bytes;

	return in_slot < at.container_bytes && in_slot + bytes >= at.container_bytes;
}

static int read_image(void *unused, uint32_t address, uint8_t *to, uint32_t bytes)
{
	(void)unused;
	if (!in_journal(address, bytes))
		return -1;
	memcpy(to, image + (address - at.journal), bytes);
	return 0;
}

static int program(void *unused, uint32_t address, const uint8_t *from, uint32_t bytes)
{
	(void)unused;
	if (!bytes || bytes > at.page_bytes || address % at.page_bytes + bytes > at.page_bytes ||
	    !in_journal(address, bytes) || writer_busy() == 1)
		return -1;
	const uint32_t offset = address - at.journal;
	const struct writer_job job = { offset, image + offset, bytes, ends_a_save(offset, bytes) };

	memcpy(image + offset, from, bytes);
	return writer_give(&job) ? 0 : -1;
}

static int erase(void *unused, uint32_t address)
{
	const uint32_t block = address - address % at.block_bytes;

	(void)unused;
	if (!in_journal(block, at.block_bytes))
		return -1;
	const uint32_t offset = block - at.journal;
	const struct writer_job job = { offset, image + offset, at.block_bytes, false };

	if (writer_busy() != 1)
		memset(image + offset, 0xff, at.block_bytes);
	return writer_give(&job) ? 0 : -1;
}

static int busy(void *unused)
{
	(void)unused;
	return writer_busy();
}

static uint64_t now_us(void *unused)
{
	struct timespec now;

	(void)unused;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
}

const char *saved_state_open(const char *path, const struct saved_state_layout *layout, const struct nvm_flash **port)
{
	static const struct nvm_flash calls = { read_image, program, erase, busy, now_us, NULL };
	const char *why;

	at = *layout;
	image = aligned_alloc(STATE_FILE_ALIGN, at.journal_bytes);
	if (!image)
		return refusal("saved state: no memory for %u bytes", (unsigned)at.journal_bytes);
	why = state_file_open(path, at.journal, image, at.journal_bytes, &file);
	if (!why) {
		why = writer_start(file, path);
		if (why)
			close(file);
	}
	if (why) {
		free(image);
		return why;
	}
	*port = &calls;
	return NULL;
}

struct saved_state_counts saved_state_counts(void)
{
	const struct writer_counts counts = writer_counts();

	return (struct saved_state_counts){ counts.syncs, counts.failures, counts.longest_sync_us };
}

void saved_state_close(void)
{
	writer_stop();
	close(file);
	free(image);
}
