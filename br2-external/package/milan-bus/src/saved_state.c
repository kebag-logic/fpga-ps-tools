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

#include "report.h"
#include "state_file.h"
#include "state_writer.h"

static struct saved_state_layout layout;
static uint8_t *image;		// the journal: as the disk had it at the start, and every write since
static struct state_file file;

static bool in_journal(uint32_t address, uint32_t bytes)
{
	return address >= layout.journal && bytes <= layout.journal_bytes &&
	       address - layout.journal <= layout.journal_bytes - bytes;
}

static bool ends_a_save(const struct journal_part *write)
{
	const uint32_t in_slot = write->place % layout.slot_bytes;

	return in_slot < layout.container_bytes && in_slot + write->bytes >= layout.container_bytes;
}

static int read_image(void *unused, uint32_t address, uint8_t *to, uint32_t bytes)
{
	(void)unused;
	if (!in_journal(address, bytes))
		return -1;
	memcpy(to, image + (address - layout.journal), bytes);
	return 0;
}

static int program(void *unused, uint32_t address, const uint8_t *from, uint32_t bytes)
{
	(void)unused;
	if (!bytes || bytes > layout.page_bytes || address % layout.page_bytes + bytes > layout.page_bytes ||
	    !in_journal(address, bytes) || writer_state() == WRITER_RUNS)
		return -1;
	struct writer_job job = { .write = { address - layout.journal, bytes } };

	if (ends_a_save(&job.write))
		job.save = (struct journal_part){ job.write.place - job.write.place % layout.slot_bytes, layout.container_bytes };
	memcpy(image + job.write.place, from, bytes);
	writer_give(&job);
	return 0;
}

static int erase(void *unused, uint32_t address)
{
	const uint32_t block = address - address % layout.block_bytes;

	(void)unused;
	if (!in_journal(block, layout.block_bytes) || writer_state() == WRITER_RUNS)
		return -1;
	const struct writer_job job = { .write = { block - layout.journal, layout.block_bytes } };

	memset(image + job.write.place, 0xff, layout.block_bytes);
	writer_give(&job);
	return 0;
}

static int busy(void *unused)
{
	(void)unused;
	return writer_state();
}

static uint64_t now_us(void *unused)
{
	struct timespec now;

	(void)unused;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
}

const char *saved_state_open(const char *path, const struct saved_state_layout *of_the_store,
			     const struct nvm_flash **port)
{
	static const struct nvm_flash calls = { read_image, program, erase, busy, now_us, NULL };
	const char *why;

	layout = *of_the_store;
	image = aligned_alloc(STATE_FILE_ALIGN, layout.journal_bytes);
	if (!image)
		return refusal("saved state: no memory for %u bytes", (unsigned)layout.journal_bytes);
	why = state_file_open(path, layout.journal, image, layout.journal_bytes, &file);
	if (!why) {
		why = writer_start(&file, image, path);
		if (why)
			state_file_close(&file);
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
	state_file_close(&file);
	free(image);
}
