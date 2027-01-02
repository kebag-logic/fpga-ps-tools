// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// state_writer.h: the one thread that waits for the disk, so that the control
// loop never does. It has no real-time priority and takes no signal.
//
// One job at a time, handed over without a lock: behind a lock the loop could
// wait for this thread, which gets the CPU only when nobody else wants it.

#ifndef STATE_WRITER_H
#define STATE_WRITER_H

#include <stdint.h>

#include "state_file.h"

struct journal_part {
	uint32_t place;		// from the journal's first byte
	uint32_t bytes;
};

struct writer_job {
	struct journal_part write;
	// 0 bytes: nothing more. Else this write ends that save: it is synced, and
	// then the disk is asked whether it has it.
	struct journal_part save;
};

struct writer_counts {
	uint32_t syncs, failures;	// saves that the disk has; jobs that failed
	uint32_t longest_sync_us;	// from writer_give until the disk has shown the save
};

enum writer_state { WRITER_FAILED = -1, WRITER_WENT_WELL = 0, WRITER_RUNS = 1 };

// Writes from `journal`, whose part a job names stays as it is until the job has
// ended. `path` is for the log. NULL, or the refusal.
const char *writer_start(const struct state_file *file, const uint8_t *journal, const char *path);
// Not while a job runs.
void writer_give(const struct writer_job *job);
// Of the job that was given last.
enum writer_state writer_state(void);
struct writer_counts writer_counts(void);
// Waits for the job that runs.
void writer_stop(void);

#endif
