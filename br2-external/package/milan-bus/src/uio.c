// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// uio.c: the fabric's window and its interrupt through /dev/uio0.
//
// Memory ordering (CHI-P05): the kernel maps these pages uncached and strongly
// ordered (uio_mmap_physical, pgprot_noncached), and each access is one
// volatile 32-bit load or store. So the fabric sees them in program order, and
// a record's words are there before its doorbell.

#include "uio.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#include "report.h"

#define DEVICE "/dev/uio0"
#define SYSFS "/sys/class/uio/uio0/"
#define DRIVER_NAME "milan-chi"

const char UIO_NO_WINDOW[] = "Linux has no " DEVICE ": no complete fabric load at this start";

static int device = -1;
static volatile uint32_t *window[BLOCKS];

static uint32_t uio_load(enum block block, uint32_t offset)
{
	return window[block][offset / 4];
}

static void uio_store(enum block block, uint32_t offset, uint32_t value)
{
	window[block][offset / 4] = value;
}

static bool uio_arm(void)
{
	const int32_t on = 1;

	return write(device, &on, sizeof(on)) == sizeof(on);
}

static enum irq_wait uio_wait_irq(unsigned most_ms)
{
	struct pollfd wait = { .fd = device, .events = POLLIN };
	int32_t count;
	int ready = poll(&wait, 1, (int)most_ms);

	if (ready == 0)
		return IRQ_TIMEOUT;
	if (ready < 0)
		return errno == EINTR ? IRQ_SIGNAL : IRQ_BROKEN;
	// Without this read the next poll would return at once, for the same interrupt
	if (read(device, &count, sizeof(count)) != sizeof(count))
		return errno == EINTR ? IRQ_SIGNAL : IRQ_BROKEN;
	return IRQ_CAME;
}

static uint64_t linux_clock_us(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000 + (uint64_t)now.tv_nsec / 1000;
}

static void linux_sleep_us(unsigned us)
{
	const struct timespec time = { .tv_sec = us / 1000000, .tv_nsec = us % 1000000 * 1000L };

	nanosleep(&time, NULL);
}

static const struct port uio_port = {
	uio_load, uio_store, uio_arm, uio_wait_irq, linux_clock_us, linux_sleep_us,
};

// The bytes of a small file, with a 0 behind them; -1 if it cannot be read.
static ssize_t read_file(const char *path, char *to, size_t size)
{
	int file = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t got;

	if (file < 0)
		return -1;
	got = read(file, to, size - 1);
	close(file);
	to[got > 0 ? got : 0] = 0;
	return got;
}

// A text attribute of the device, without its end of line.
static bool attribute(const char *name, char *to, size_t size)
{
	char path[128];

	snprintf(path, sizeof(path), SYSFS "%s", name);
	if (read_file(path, to, size) < 1)
		return false;
	to[strcspn(to, "\n")] = 0;
	return to[0] != 0;
}

static const char *check_map(unsigned number)
{
	const struct block_place *wanted = &block_places[number];
	const struct {
		const char *name;
		unsigned long value;
	} numbers[] = { { "addr", wanted->address }, { "size", wanted->bytes }, { "offset", 0 } };
	char name[32], text[64], *end;

	snprintf(name, sizeof(name), "maps/map%u/name", number);
	if (!attribute(name, text, sizeof(text)))
		return refusal("map%u is missing", number);
	if (strcmp(text, wanted->name))
		return refusal("map%u has the name '%s', not '%s'", number, text, wanted->name);
	for (unsigned i = 0; i < sizeof(numbers) / sizeof(numbers[0]); i++) {
		snprintf(name, sizeof(name), "maps/map%u/%s", number, numbers[i].name);
		if (!attribute(name, text, sizeof(text)))
			return refusal("%s is missing or empty", name);
		errno = 0;
		unsigned long value = strtoul(text, &end, 0);
		if (errno || end == text || *end || value != numbers[i].value)
			return refusal("%s is '%s', not %#lx", name, text, numbers[i].value);
	}
	return NULL;
}

// U-Boot's start script writes the sum and the size of the file into the node
// behind a load that went well. It is the script's word, not the fabric's.
static const char *check_load_record(void)
{
	static const char *const cells[] = { "fabric-crc32", "fabric-size" };
	uint32_t value[2];

	for (unsigned i = 0; i < 2; i++) {
		char path[128], text[8];

		snprintf(path, sizeof(path), SYSFS "device/of_node/%s", cells[i]);
		if (read_file(path, text, sizeof(text)) != 4)
			return refusal("the window has no record of a loaded fabric (%s)", cells[i]);
		value[i] = (uint32_t)(uint8_t)text[0] << 24 | (uint32_t)(uint8_t)text[1] << 16 |
			   (uint32_t)(uint8_t)text[2] << 8 | (uint8_t)text[3];
	}
	if (!value[1])
		return refusal("the record of the loaded fabric says 0 bytes");
	report("the loaded fabric file: crc32 %08x, %u bytes", (unsigned)value[0], (unsigned)value[1]);
	return NULL;
}

static const char *check_device(void)
{
	char text[64];
	const char *why;

	if (!attribute("name", text, sizeof(text)))
		return UIO_NO_WINDOW;
	if (strncmp(text, DRIVER_NAME, strlen(DRIVER_NAME)))
		return refusal("uio0 is '%s', not the fabric's window", text);
	if (!attribute("device/of_node/status", text, sizeof(text)) || strcmp(text, "okay"))
		return refusal("the window's node is not 'okay'");
	for (unsigned i = 0; i < BLOCKS; i++)
		if ((why = check_map(i)))
			return why;
	snprintf(text, sizeof(text), SYSFS "maps/map%u", BLOCKS);
	if (!access(text, F_OK))
		return refusal("there are more than %u maps", BLOCKS);
	return check_load_record();
}

static const char *open_device(void)
{
	char text[32], found[32];
	struct stat status;

	device = open(DEVICE, O_RDWR | O_CLOEXEC);
	if (device < 0)
		return refusal(DEVICE ": %s", strerror(errno));
	if (fstat(device, &status) || !attribute("dev", text, sizeof(text)))
		return refusal(DEVICE " has no device number");
	snprintf(found, sizeof(found), "%u:%u", major(status.st_rdev), minor(status.st_rdev));
	if (!S_ISCHR(status.st_mode) || strcmp(text, found))
		return refusal(DEVICE " is not the device %s", text);
	if (flock(device, LOCK_EX | LOCK_NB))
		return refusal("another program uses " DEVICE);
	return NULL;
}

const char *uio_open(const struct port **port)
{
	const char *why = check_device();

	if (!why)
		why = open_device();
	if (why)
		return why;
	for (unsigned i = 0; i < BLOCKS; i++) {
		// uio takes the number of the map as an offset in pages
		void *at = mmap(NULL, block_places[i].bytes, PROT_READ | PROT_WRITE, MAP_SHARED,
				device, (off_t)i * sysconf(_SC_PAGESIZE));
		if (at == MAP_FAILED)
			return refusal("map%u cannot be mapped: %s", i, strerror(errno));
		window[i] = at;
	}
	*port = &uio_port;
	return NULL;
}
