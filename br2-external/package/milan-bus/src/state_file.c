// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// state_file.c: the file that holds the saved state.

#define _GNU_SOURCE	// O_DIRECT

#include "state_file.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <libgen.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "report.h"

#define TITLE "milan saved state"

static void fill_head(char head[STATE_FILE_HEAD_BYTES], uint32_t address, uint32_t bytes)
{
	memset(head, 0, STATE_FILE_HEAD_BYTES);
	snprintf(head, STATE_FILE_HEAD_BYTES, TITLE ", version 1, journal at 0x%08" PRIx32 ", %" PRIu32 " bytes\n",
		 address, bytes);
}

static bool write_all(int file, off_t at, const void *from, size_t bytes)
{
	const uint8_t *next = from;

	while (bytes) {
		ssize_t done = pwrite(file, next, bytes, at);

		if (done < 0 && errno == EINTR)
			continue;
		if (done <= 0) {
			if (!done)
				errno = EIO;
			return false;
		}
		next += done;
		at += done;
		bytes -= (size_t)done;
	}
	return true;
}

static bool read_all(int file, off_t at, void *to, size_t bytes)
{
	uint8_t *next = to;

	while (bytes) {
		ssize_t done = pread(file, next, bytes, at);

		if (done < 0 && errno == EINTR)
			continue;
		if (done <= 0) {
			if (!done)
				errno = EIO;
			return false;
		}
		next += done;
		at += done;
		bytes -= (size_t)done;
	}
	return true;
}

static bool write_empty(int file, uint32_t address, uint32_t bytes)
{
	char block[STATE_FILE_HEAD_BYTES];

	fill_head(block, address, bytes);
	if (!write_all(file, 0, block, sizeof(block)))
		return false;
	// Real bytes, not a hole: a disk that fills up later has no say in a save
	memset(block, 0xff, sizeof(block));
	for (uint32_t at = 0; at < bytes; at += sizeof(block))
		if (!write_all(file, STATE_FILE_HEAD_BYTES + (off_t)at, block, sizeof(block)))
			return false;
	return fsync(file) == 0;
}

static bool sync_folder_of(const char *path)
{
	char copy[PATH_MAX];

	snprintf(copy, sizeof(copy), "%s", path);
	int folder = open(dirname(copy), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (folder < 0)
		return false;
	bool good = fsync(folder) == 0;
	int reason = errno;
	close(folder);
	errno = reason;
	return good;
}

// Under another name first: a cut leaves no file or a whole one.
static const char *make(const char *path, uint32_t address, uint32_t bytes)
{
	char fresh[PATH_MAX];

	if (snprintf(fresh, sizeof(fresh), "%s.new", path) >= (int)sizeof(fresh))
		return refusal("saved state: the file's name is too long");
	int file = open(fresh, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (file < 0)
		return refusal("saved state: there is no %s, and it cannot be made: %s", path, strerror(errno));
	bool good = write_empty(file, address, bytes);
	int reason = errno;
	close(file);
	if (good && !rename(fresh, path) && sync_folder_of(path)) {
		report("saved state: there was no %s, made a new, empty one", path);
		return NULL;
	}
	if (good)
		reason = errno;
	unlink(fresh);
	return refusal("saved state: there is no %s, and it cannot be made: %s", path, strerror(reason));
}

// After a failed sync, or when a program was killed before its sync, Linux's
// memory may hold a container that the disk does not. The store would take it
// for saved and erase the only good one. So: to the disk, then from the disk.
static bool read_disk(int file, char *head, uint8_t *journal, uint32_t bytes)
{
	const int flags = fcntl(file, F_GETFL);

	return fsync(file) == 0 && flags >= 0 && fcntl(file, F_SETFL, flags | O_DIRECT) == 0 &&
	       read_all(file, 0, head, STATE_FILE_HEAD_BYTES) && read_all(file, STATE_FILE_HEAD_BYTES, journal, bytes) &&
	       fcntl(file, F_SETFL, flags) == 0;
}

static const char *check_head(const char *path, char *head, uint32_t address, uint32_t bytes)
{
	char wanted[STATE_FILE_HEAD_BYTES];

	fill_head(wanted, address, bytes);
	if (!memcmp(head, wanted, sizeof(wanted)))
		return NULL;
	head[strcspn(head, "\n")] = 0;
	head[100] = 0;
	wanted[strcspn(wanted, "\n")] = 0;
	if (memcmp(head, TITLE, strlen(TITLE)) || !strcmp(head, wanted))
		return refusal("saved state: %s is not a file of saved state", path);
	return refusal("saved state: %s is \"%s\", not \"%s\"", path, head, wanted);
}

static const char *check_and_read(const char *path, int file, uint32_t address, uint8_t *journal, uint32_t bytes)
{
	static _Alignas(STATE_FILE_ALIGN) char head[STATE_FILE_HEAD_BYTES];
	const int64_t wanted = (int64_t)STATE_FILE_HEAD_BYTES + bytes;
	struct stat is;

	if (fstat(file, &is))
		return refusal("saved state: %s: %s", path, strerror(errno));
	if (!S_ISREG(is.st_mode))
		return refusal("saved state: %s is not a plain file", path);
	if (is.st_size != wanted)
		return refusal("saved state: %s has %" PRId64 " bytes, not %" PRId64, path, (int64_t)is.st_size, wanted);
	if (!read_disk(file, head, journal, bytes))
		return refusal("saved state: %s cannot be read from its disk: %s", path, strerror(errno));
	return check_head(path, head, address, bytes);
}

const char *state_file_open(const char *path, uint32_t address, uint8_t *journal, uint32_t bytes, int *file)
{
	const char *why = NULL;

	*file = open(path, O_RDWR | O_CLOEXEC);
	if (*file < 0 && errno == ENOENT) {
		why = make(path, address, bytes);
		if (why)
			return why;
		*file = open(path, O_RDWR | O_CLOEXEC);
	}
	if (*file < 0)
		return refusal("saved state: %s does not open: %s", path, strerror(errno));
	why = check_and_read(path, *file, address, journal, bytes);
	if (why)
		close(*file);
	return why;
}

bool state_file_write(int file, uint32_t at, const uint8_t *from, uint32_t bytes)
{
	return write_all(file, STATE_FILE_HEAD_BYTES + (off_t)at, from, bytes);
}

bool state_file_sync(int file)
{
	return fdatasync(file) == 0;
}
