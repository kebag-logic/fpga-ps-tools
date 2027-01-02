// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// state_writer.c: the one thread that waits for the disk.

#include "state_writer.h"

#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>

#include "report.h"
#include "saved_state.h"
#include "state_file.h"

// All memory is locked, so a stack of the usual 8 MiB would be taken whole.
#define STACK_BYTES (64u * 1024u)

// Beside errno's values: no error, and yet the disk holds something else
#define DISK_DIFFERS (-1)

struct trouble {
	int reason;		// 0: none
	bool in_look;		// it is the look at the disk that failed
};

static struct {
	pthread_t thread;
	sem_t work;
	struct state_file file;
	const uint8_t *journal;
	const char *path;
	atomic_bool stopping;
	atomic_int state;		// hands `job` over, both ways
	struct writer_job job;
	uint64_t given_us;
	struct trouble last;		// one line in the log for a row of the same error
	atomic_uint syncs, failures, longest_sync_us;
} writer;

static uint64_t clock_us(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
}

// A disk can report success and have written something else, and the store reads
// only memory. It would erase the last good save next.
static int compare_with_disk(const struct journal_part *save)
{
	static _Alignas(STATE_FILE_ALIGN) uint8_t page[STATE_FILE_ALIGN];

	for (uint32_t place = save->place - save->place % sizeof(page); place < save->place + save->bytes;
	     place += sizeof(page)) {
		if (!state_file_read(&writer.file, place, page, sizeof(page)))
			return errno;
		if (memcmp(page, writer.journal + place, sizeof(page)))
			return DISK_DIFFERS;
	}
	return 0;
}

static struct trouble carry_out(const struct writer_job *job)
{
	if (!state_file_write(&writer.file, job->write.place, writer.journal + job->write.place, job->write.bytes))
		return (struct trouble){ .reason = errno };
	if (!job->save.bytes)
		return (struct trouble){ 0 };
	if (!state_file_sync(&writer.file))
		return (struct trouble){ .reason = errno };
	const int reason = compare_with_disk(&job->save);
	return (struct trouble){ reason, .in_look = reason && reason != DISK_DIFFERS };
}

static void do_job(void)
{
	const bool ends_a_save = writer.job.save.bytes != 0;
	const struct trouble now = carry_out(&writer.job);
	const uint64_t took_us = clock_us() - writer.given_us;

	if (now.reason)
		atomic_fetch_add(&writer.failures, 1u);
	else if (ends_a_save) {
		atomic_fetch_add(&writer.syncs, 1u);
		if (took_us > atomic_load(&writer.longest_sync_us))
			atomic_store(&writer.longest_sync_us, took_us < UINT32_MAX ? (unsigned)took_us : UINT32_MAX);
	}
	// From here on the loop may give the next job: writer.job and given_us are its own again
	atomic_store(&writer.state, now.reason ? WRITER_FAILED : WRITER_WENT_WELL);

	// The console is slow; the store need not wait for it, either
	if (now.reason && (now.reason != writer.last.reason || now.in_look != writer.last.in_look))
		report_aside("saved state: %s %s: %s", writer.path,
			     now.in_look ? "cannot be read after its sync" : "cannot be written",
			     now.reason == DISK_DIFFERS ? "the disk reports success and holds other bytes" : strerror(now.reason));
	if (now.reason || ends_a_save)
		writer.last = now;
	if (took_us > SAVED_STATE_LIMIT_MS * UINT64_C(1000))
		report_aside("saved state: the disk held a write to %s for %" PRIu64 " ms, the store waits only %u ms", writer.path,
			     took_us / 1000u, SAVED_STATE_LIMIT_MS);
}

static void *work(void *unused)
{
	(void)unused;
	for (;;) {
		sem_wait(&writer.work);
		if (atomic_load(&writer.state) == WRITER_RUNS)
			do_job();
		if (atomic_load(&writer.stopping))
			return NULL;
	}
}

static int start_thread(void)
{
	const struct sched_param none = { .sched_priority = 0 };
	sigset_t all, before;
	pthread_attr_t as;

	int wrong = pthread_attr_init(&as);
	if (wrong)
		return wrong;
	pthread_attr_setstacksize(&as, STACK_BYTES);
	// Without these two it would have the loop's own priority
	pthread_attr_setinheritsched(&as, PTHREAD_EXPLICIT_SCHED);
	pthread_attr_setschedpolicy(&as, SCHED_OTHER);
	pthread_attr_setschedparam(&as, &none);
	// A signal must end the loop's wait, and only the loop waits for one
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &before);
	wrong = pthread_create(&writer.thread, &as, work, NULL);
	pthread_sigmask(SIG_SETMASK, &before, NULL);
	pthread_attr_destroy(&as);
	return wrong;
}

const char *writer_start(const struct state_file *file, const uint8_t *journal, const char *path)
{
	writer.file = *file;
	writer.journal = journal;
	writer.path = path;
	writer.last = (struct trouble){ 0 };
	atomic_store(&writer.stopping, false);
	atomic_store(&writer.state, WRITER_WENT_WELL);
	atomic_store(&writer.syncs, 0u);
	atomic_store(&writer.failures, 0u);
	atomic_store(&writer.longest_sync_us, 0u);
	sem_init(&writer.work, 0, 0);
	int wrong = start_thread();
	return wrong ? refusal("saved state: no thread to write it: %s", strerror(wrong)) : NULL;
}

void writer_give(const struct writer_job *job)
{
	writer.job = *job;
	writer.given_us = clock_us();
	atomic_store(&writer.state, WRITER_RUNS);
	sem_post(&writer.work);
}

enum writer_state writer_state(void)
{
	return (enum writer_state)atomic_load(&writer.state);
}

struct writer_counts writer_counts(void)
{
	return (struct writer_counts){ atomic_load(&writer.syncs), atomic_load(&writer.failures),
				       atomic_load(&writer.longest_sync_us) };
}

void writer_stop(void)
{
	atomic_store(&writer.stopping, true);
	sem_post(&writer.work);
	pthread_join(writer.thread, NULL);
	sem_destroy(&writer.work);
}
