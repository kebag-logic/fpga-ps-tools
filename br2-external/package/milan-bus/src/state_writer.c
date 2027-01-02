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
#include <string.h>
#include <time.h>

#include "report.h"
#include "saved_state.h"
#include "state_file.h"

// All memory is locked, so a stack of the usual 8 MiB would be taken whole.
#define STACK_BYTES (64u * 1024u)

enum { WENT_WELL = 0, RUNS = 1, FAILED = -1 };

static struct {
	pthread_t thread;
	sem_t work;
	int file;
	const char *path;
	atomic_bool stopping;
	atomic_int state;		// hands `job` over, both ways
	struct writer_job job;
	uint64_t given_us;
	int last_reason;		// one line in the log for a row of the same error
	atomic_uint refused;		// jobs that came while this one ran
	atomic_uint syncs, failures, longest_sync_us;
} writer;

static uint64_t clock_us(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
}

static void say_if_too_long(uint64_t took_us, unsigned refused)
{
	if (took_us <= SAVED_STATE_LIMIT_MS * UINT64_C(1000))
		return;
	report_aside("saved state: %s held a write for %" PRIu64 " ms, the store waits %u ms: that save failed%s", writer.path,
		     took_us / 1000u, SAVED_STATE_LIMIT_MS,
		     refused + 1u >= SAVED_STATE_TRIES ? ", and the change is given up until the next one" : "");
}

static void do_job(void)
{
	const struct writer_job *job = &writer.job;
	const bool good = state_file_write(writer.file, job->at, job->from, job->bytes) &&
			  (!job->sync || state_file_sync(writer.file));
	const int reason = good ? 0 : errno;
	const uint64_t took_us = clock_us() - writer.given_us;
	const unsigned refused = atomic_exchange(&writer.refused, 0u);
	const bool synced = job->sync;

	if (good && synced) {
		atomic_fetch_add(&writer.syncs, 1u);
		if (took_us > atomic_load(&writer.longest_sync_us))
			atomic_store(&writer.longest_sync_us, took_us < UINT32_MAX ? (unsigned)took_us : UINT32_MAX);
	}
	if (!good)
		atomic_fetch_add(&writer.failures, 1u);
	atomic_store(&writer.state, good ? WENT_WELL : FAILED);

	// The console is slow; the store need not wait for it, either
	if (!good && reason != writer.last_reason)
		report_aside("saved state: %s cannot be written: %s", writer.path, strerror(reason));
	if (!good || synced)
		writer.last_reason = reason;
	say_if_too_long(took_us, refused);
}

static void *work(void *unused)
{
	(void)unused;
	for (;;) {
		sem_wait(&writer.work);
		if (atomic_load(&writer.state) == RUNS)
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

const char *writer_start(int file, const char *path)
{
	writer.file = file;
	writer.path = path;
	writer.last_reason = 0;
	atomic_store(&writer.stopping, false);
	atomic_store(&writer.state, WENT_WELL);
	atomic_store(&writer.refused, 0u);
	atomic_store(&writer.syncs, 0u);
	atomic_store(&writer.failures, 0u);
	atomic_store(&writer.longest_sync_us, 0u);
	sem_init(&writer.work, 0, 0);
	int wrong = start_thread();
	return wrong ? refusal("saved state: no thread to write it: %s", strerror(wrong)) : NULL;
}

bool writer_give(const struct writer_job *job)
{
	if (writer_busy() == RUNS) {
		atomic_fetch_add(&writer.refused, 1u);
		return false;
	}
	writer.job = *job;
	writer.given_us = clock_us();
	atomic_store(&writer.refused, 0u);
	atomic_store(&writer.state, RUNS);
	sem_post(&writer.work);
	return true;
}

int writer_busy(void)
{
	return atomic_load(&writer.state);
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
