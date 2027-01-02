// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// store_seam.c: leads the store's own tests through our port. They ask for
// nvm_fmodel_port, the port of their media model; the linker gives them the port
// below instead: ours, on a real file, whose writes the media model takes, too,
// with its torn writes, its refusals, its hangs and its time.
//
//   test, store -> port below -> saved_state.c -> worker -> write_through
//                                                            |        |
//                                                    nvm_fmodel.c   the file, as the model then is
//
// Two things the model can do and our port cannot, so the seam adds them: a read
// costs time and can fail or lie, and that only where a test has asked for it.
// Otherwise our bytes must be the model's.
//
// One thing our port can do and the model's cannot: the worker finds a page that
// the medium has dropped or changed before the store reads it back. The tests want
// the store to find it. So from such a fault until the next power-on the worker's
// look is blind: a dropped program, a flipped bit, a stuck erase. With any other
// fault, a hang, a refusal, a cut or a fault of a read, it sees. The last line counts.

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "nvm_fmodel.h"
#include "nvm_shape.h"
#include "saved_state.h"
#include "state_file.h"

// The tests look at today's journal, too, which lies right behind the store's.
#define WINDOW_BYTES (NVM_LEGACY_A + MILAN_FLASH_JOURNAL_SIZE - NVM_JOURNAL_OFFSET)
_Static_assert(NVM_LEGACY_A == NVM_JOURNAL_OFFSET + NVM_JOURNAL_SIZE, "the two journals are not side by side");
_Static_assert(WINDOW_BYTES % STATE_FILE_ALIGN == 0u, "the window is not whole pages");

static const struct nvm_flash *ours;
static char path[300];
static uint8_t filed[WINDOW_BYTES];	// what the file holds
static unsigned starts, jobs;		// for store_tests.py: the tests did come this way
static unsigned looks, blind_looks;	// pages that the worker has read back
static bool reads_may_lie;		// a test has asked for a fault of the medium at rest or in a read
static bool look_is_blind;		// for one that changes what was written

// The worker stands in its write until the model's device is no longer busy.
static struct {
	pthread_mutex_t mutex;
	pthread_cond_t moved;
	bool stands, may_go, fails;
} worker = { .mutex = PTHREAD_MUTEX_INITIALIZER, .moved = PTHREAD_COND_INITIALIZER };

__attribute__((noreturn)) static void broken(const char *what)
{
	fprintf(stderr, "store_seam.c: %s\n", what);
	abort();
}

ssize_t __real_pwrite(int file, const void *from, size_t bytes, off_t at);

// The file as the model is now, in the pages that differ.
static void file_follows_model(int file, uint32_t from, uint32_t bytes)
{
	const uint8_t *model = nvm_fmodel_mem + NVM_JOURNAL_OFFSET;

	for (uint32_t at = from & ~255u; at < from + bytes; at += 256u) {
		if (!memcmp(filed + at, model + at, 256u))
			continue;
		memcpy(filed + at, model + at, 256u);
		if (__real_pwrite(file, model + at, 256u, STATE_FILE_HEAD_BYTES + (off_t)at) != 256)
			broken("the real file does not take a write");
	}
}

// What state_file.c writes while the store runs: one job of the worker.
static ssize_t write_through(int file, const uint8_t *from, size_t bytes, uint32_t at)
{
	const uint32_t address = NVM_JOURNAL_OFFSET + at;
	const int refused = bytes == NVM_ERASE_BLOCK ? nvm_fmodel_erase(NULL, address)
						     : nvm_fmodel_program(NULL, address, from, (uint32_t)bytes);

	jobs++;
	if (refused) {
		errno = EIO;
		return -1;
	}
	file_follows_model(file, at, (uint32_t)bytes);
	pthread_mutex_lock(&worker.mutex);
	worker.stands = true;
	pthread_cond_broadcast(&worker.moved);
	while (!worker.may_go)
		pthread_cond_wait(&worker.moved, &worker.mutex);
	const bool fails = worker.fails;
	worker.stands = worker.may_go = worker.fails = false;
	pthread_cond_broadcast(&worker.moved);
	pthread_mutex_unlock(&worker.mutex);
	errno = EIO;
	return fails ? -1 : (ssize_t)bytes;
}

ssize_t __wrap_pwrite(int file, const void *from, size_t bytes, off_t at)
{
	if (!ours)	// the file is being made
		return __real_pwrite(file, from, bytes, at);
	return write_through(file, from, bytes, (uint32_t)(at - STATE_FILE_HEAD_BYTES));
}

// The model is the disk here; the real one would only cost time. So nothing is
// synced, and a read past Linux's memory comes from there.
int __real_open(const char *name, int flags, ...);
int __wrap_open(const char *name, int flags, ...)
{
	va_list list;

	va_start(list, flags);
	const int mode = flags & O_CREAT ? va_arg(list, int) : 0;
	va_end(list);
	return __real_open(name, flags & ~O_DIRECT, mode);
}

ssize_t __real_pread(int file, void *to, size_t bytes, off_t at);
ssize_t __wrap_pread(int file, void *to, size_t bytes, off_t at)
{
	if (!ours)	// a start
		return __real_pread(file, to, bytes, at);
	looks++;
	if (!look_is_blind)
		return __real_pread(file, to, bytes, at);
	blind_looks++;
	const uint32_t address = NVM_JOURNAL_OFFSET + (uint32_t)(at - STATE_FILE_HEAD_BYTES);
	if (ours->read(NULL, address, to, (uint32_t)bytes))
		broken("the worker looks outside the journal");
	return (ssize_t)bytes;
}

int __wrap_statx(int folder, const char *name, int flags, unsigned mask, struct statx *is)
{
	(void)folder, (void)name, (void)flags;
	*is = (struct statx){ .stx_mask = mask & STATX_DIOALIGN, .stx_dio_mem_align = 512, .stx_dio_offset_align = 512 };
	return 0;
}

int __wrap_fsync(int file)
{
	(void)file;
	return 0;
}

int __wrap_fdatasync(int file)
{
	(void)file;
	return 0;
}

int __wrap_clock_gettime(clockid_t clock, struct timespec *now)
{
	const uint64_t ns = nvm_fmodel_now_ns();

	if (clock != CLOCK_MONOTONIC)
		broken("the port asks for another clock than CLOCK_MONOTONIC");
	now->tv_sec = (time_t)(ns / 1000000000u);
	now->tv_nsec = (long)(ns % 1000000000u);
	return 0;
}

// Until the worker stands in its write or its job has ended.
static void let_worker_come(void)
{
	pthread_mutex_lock(&worker.mutex);
	while (!worker.stands && ours->busy(NULL) == 1) {
		pthread_mutex_unlock(&worker.mutex);
		sched_yield();
		pthread_mutex_lock(&worker.mutex);
	}
	pthread_mutex_unlock(&worker.mutex);
}

static void let_worker_go(bool fails)
{
	pthread_mutex_lock(&worker.mutex);
	if (worker.stands) {
		worker.fails = fails;
		worker.may_go = true;
		pthread_cond_broadcast(&worker.moved);
		while (worker.stands)
			pthread_cond_wait(&worker.moved, &worker.mutex);
	}
	pthread_mutex_unlock(&worker.mutex);
	while (ours->busy(NULL) == 1)
		sched_yield();
}

static void end_program(void)
{
	if (!ours)
		return;
	let_worker_go(true);
	saved_state_close();
	ours = NULL;
}

// A start of the program: the port reads the file, which holds what the medium holds.
static void start_program(void)
{
	static bool made;
	const struct saved_state_layout layout = {
		NVM_JOURNAL_OFFSET, WINDOW_BYTES, NVM_SLOT_BYTES, NVM_IMG_LEN, NVM_FLASH_PAGE, NVM_ERASE_BLOCK,
	};
	const struct nvm_flash *port;
	const char *why;

	if (!made) {
		const char *folder = getenv("TMPDIR");

		snprintf(path, sizeof(path), "%s/state-%d", folder ? folder : "/tmp", (int)getpid());
		unlink(path);
		why = saved_state_open(path, &layout, &port);
		if (why)
			broken(why);
		saved_state_close();
		memset(filed, 0xff, sizeof(filed));
		made = true;
	}
	const int file = open(path, O_WRONLY | O_CLOEXEC);
	if (file < 0)
		broken("the file is gone");
	file_follows_model(file, 0, WINDOW_BYTES);
	close(file);
	why = saved_state_open(path, &layout, &port);
	if (why)
		broken(why);
	ours = port;
	starts++;
}

static void need_program(void)
{
	if (!ours)
		start_program();
}

static int seam_read(void *ctx, uint32_t address, uint8_t *to, uint32_t bytes)
{
	static uint8_t model[1u << 20];

	need_program();
	if (nvm_fmodel_read(ctx, address, model, bytes))
		return -1;	// the medium's fault; memory has none
	if (ours->read(ctx, address, to, bytes))
		broken("our port does not read what the model reads");
	if (memcmp(to, model, bytes)) {
		if (!reads_may_lie)
			broken("our port reads other bytes than the medium holds");
		memcpy(to, model, bytes);
	}
	return 0;
}

static int seam_program(void *ctx, uint32_t address, const uint8_t *from, uint32_t bytes)
{
	need_program();
	const int refused = ours->program(ctx, address, from, bytes);

	let_worker_come();
	return refused;
}

static int seam_erase(void *ctx, uint32_t address)
{
	need_program();
	const int refused = ours->erase(ctx, address);

	let_worker_come();
	return refused;
}

static int seam_busy(void *ctx)
{
	need_program();
	const int model = nvm_fmodel_busy(ctx);

	if (model != 1)
		let_worker_go(model < 0);
	else if (worker.stands && ours->busy(ctx) != 1)
		broken("our port is done before the medium is");
	return ours->busy(ctx);
}

static uint64_t seam_now_us(void *ctx)
{
	need_program();
	return ours->now_us(ctx);
}

const struct nvm_flash __wrap_nvm_fmodel_port = { seam_read, seam_program, seam_erase, seam_busy, seam_now_us, NULL };

void __real_nvm_fmodel_power_on(void);
void __wrap_nvm_fmodel_power_on(void)
{
	end_program();
	reads_may_lie = look_is_blind = false;
	__real_nvm_fmodel_power_on();
}

void __real_nvm_fmodel_fault(enum nvm_fault fault, unsigned int count, unsigned int skip);
void __wrap_nvm_fmodel_fault(enum nvm_fault fault, unsigned int count, unsigned int skip)
{
	reads_may_lie |= fault != NVM_F_NONE;
	look_is_blind |= fault == NVM_F_PROGRAM_DROP || fault == NVM_F_PROGRAM_FLIP || fault == NVM_F_ERASE_STUCK;
	__real_nvm_fmodel_fault(fault, count, skip);
}

void __real_nvm_fmodel_flip(uint32_t address, unsigned int bit);
void __wrap_nvm_fmodel_flip(uint32_t address, unsigned int bit)
{
	reads_may_lie |= ours != NULL;
	look_is_blind |= ours != NULL;
	__real_nvm_fmodel_flip(address, bit);
}

__attribute__((destructor)) static void clean_up(void)
{
	end_program();
	if (path[0])
		unlink(path);
	printf("through our port: %u starts, %u jobs, %u looks, %u of them blind\n", starts, jobs, looks, blind_looks);
}
