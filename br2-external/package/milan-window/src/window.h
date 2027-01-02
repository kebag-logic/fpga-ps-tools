/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * window.h: what milan-window and milan-irq do before the first access: find
 * the fabric's window in sysfs and check that it is exactly as it must be.
 * Nothing here reads or writes the fabric.
 */
#ifndef WINDOW_H
#define WINDOW_H

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

enum { CSR, MBX, CHI, MAPS };

static const struct {
	const char *name;
	unsigned long address, size;
} maps[MAPS] = {
	[CSR] = { "csr", 0x90000000, 0x10000 },
	[MBX] = { "mbx", 0x90100000, 0x8000 },
	[CHI] = { "chi", 0x90120000, 0x1000 },
};

/* Only the tests are built with TEST_FOLDER and can look for /sys, /proc and
 * /dev in another folder. In the installed programs that would be a way around
 * the check that /dev/uio0 is the right device. */
#ifdef TEST_FOLDER
static const char *root = "";
#define TEST_OPTION "r:"
#else
static const char *const root = "";
#define TEST_OPTION ""
#endif

/* Exit codes. Each has one meaning, in both programs. */
enum { ALL_GOOD = 0, STOPPED = 1, NO_WINDOW = 2, NO_OUTPUT = 3, WRONG_USE = 64 };

/* What a program must take back before it ends. Each program has its own. It
 * runs before the last line is written: the console may be stuck. */
static void undo(void);

static void end(int code, const char *word, const char *format, ...)
{
	va_list list;

	undo();
	printf("%s: ", word);
	va_start(list, format);
	vprintf(format, list);
	va_end(list);
	printf("\n");
	exit(code);
}
#define stop(...) end(STOPPED, "STOP", __VA_ARGS__)

/* The bytes of a small file under the device's folder, or -1 */
static int get(char *to, size_t size, const char *format, ...)
{
	char path[512];
	va_list list;
	size_t used = snprintf(path, sizeof(path), "%s/sys/class/uio/uio0/", root);
	ssize_t got;
	int file;

	va_start(list, format);
	used += vsnprintf(path + used, used < sizeof(path) ? sizeof(path) - used : 0, format, list);
	va_end(list);
	if (used >= sizeof(path))
		return -1;
	file = open(path, O_RDONLY | O_CLOEXEC);
	if (file < 0)
		return -1;
	got = read(file, to, size - 1);
	close(file);
	if (got < 0)
		return -1;
	to[got] = 0;
	to[strcspn(to, "\n")] = 0;
	return got;
}

static unsigned long number(const char *format, int map)
{
	char text[64], name[64], *rest;
	unsigned long value;

	snprintf(name, sizeof(name), format, map);
	if (get(text, sizeof(text), "%s", name) < 1)
		stop("%s is missing or empty", name);
	errno = 0;
	value = strtoul(text, &rest, 0);
	if (errno || rest == text || *rest)
		stop("%s is no number: '%s'", name, text);
	return value;
}

static uint32_t cell(const char *name)
{
	char text[8];

	if (get(text, sizeof(text), "device/of_node/%s", name) != 4)
		stop("the window has no record of a loaded fabric (%s): enabled by hand?", name);
	return (uint32_t)(uint8_t)text[0] << 24 | (uint8_t)text[1] << 16 |
	       (uint8_t)text[2] << 8 | (uint8_t)text[3];
}

/* What the start script wrote down behind a complete load */
static struct {
	uint32_t crc32, size;
} loaded;

static void check_record(void)
{
	loaded.crc32 = cell("fabric-crc32");
	loaded.size = cell("fabric-size");
	if (!loaded.size)
		stop("the record says that the fabric file was empty");
}

/* An option's number */
static unsigned long count(const char *text)
{
	char *rest;
	unsigned long value = strtoul(text, &rest, 10);

	if (*text < '0' || *text > '9' || *rest || !value)
		end(WRONG_USE, "STOP", "'%s' is no number above 0", text);
	return value;
}

static void check_maps(void)
{
	char text[64];
	unsigned long value;

	if (get(text, sizeof(text), "name") < 1)
		end(NO_WINDOW, "NO WINDOW", "Linux has no /dev/uio0: no complete fabric load at this start. Nothing was read");
	if (strncmp(text, "milan-chi", 9))
		stop("uio0 is '%s', not the fabric's window", text);
	if (get(text, sizeof(text), "device/of_node/status") < 1 || strcmp(text, "okay"))
		stop("the window's node is not 'okay'");
	for (int i = 0; i < MAPS; i++) {
		if (get(text, sizeof(text), "maps/map%d/name", i) < 1)
			stop("map%d is missing", i);
		if (strcmp(text, maps[i].name))
			stop("map%d has the name '%s', not '%s'", i, text, maps[i].name);
		value = number("maps/map%d/addr", i);
		if (value != maps[i].address)
			stop("map%d has the address %#lx, not %#lx", i, value, maps[i].address);
		value = number("maps/map%d/size", i);
		if (value != maps[i].size)
			stop("map%d has the size %#lx, not %#lx", i, value, maps[i].size);
		value = number("maps/map%d/offset", i);
		if (value)
			stop("map%d begins at offset %#lx, not 0", i, value);
		printf("map%d %s %#lx %#lx\n", i, maps[i].name, maps[i].address, maps[i].size);
	}
	if (get(text, sizeof(text), "maps/map%d/name", MAPS) >= 0)
		stop("there are more than %d maps", MAPS);
}

#endif
