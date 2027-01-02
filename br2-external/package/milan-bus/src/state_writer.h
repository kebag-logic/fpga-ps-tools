// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// state_writer.h: the one thread that waits for the disk, so that the control
// loop never does. It has no real-time priority and takes no signal.
//
// One job at a time, handed over without a lock: behind a lock the loop could
// wait for this thread, which gets the CPU only when nobody else wants it.

#ifndef STATE_WRITER_H
#define STATE_WRITER_H

#include <stdbool.h>
#include <stdint.h>

struct writer_job {
	uint32_t at;		// in the journal
	const uint8_t *from;	// stays as it is until the job has ended
	uint32_t bytes;
	bool sync;		// and then all that was written is on the disk
};

struct writer_counts {
	uint32_t syncs, failures;
	uint32_t longest_sync_us;	// from writer_give to the sync's end
};

// `path` is for the log. NULL, or the refusal.
const char *writer_start(int file, const char *path);
// False, and nothing is done, while a job runs.
bool writer_give(const struct writer_job *job);
// 1 while a job runs, 0 when the last one went well, -1 when it failed.
int writer_busy(void);
struct writer_counts writer_counts(void);
// Waits for the job that runs.
void writer_stop(void);

#endif
