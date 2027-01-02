// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * milan-window: the ARM reads the fabric's register window and says whether
 * it is right. It only reads: the device file is opened and mapped read only,
 * and the interrupt is never switched on by it. See README-FABRIC.md.
 *
 * usage: milan-window [-t seconds] [-n reads] [-r folder]
 *   -t  how long NOW_MS is compared with the ARM's clock (60)
 *   -n  reads in turn after that (1000000)
 *   -r  tests only: look for /sys and /dev in this folder
 *
 * Exit code: 0 GOOD; 1 STOP, something is not right; 2 NO WINDOW, nothing was
 * read. Without one of these words as the last line there is no verdict.
 *
 * An access without a fabric behind it hangs the ARM. So nothing is read
 * before Linux shows the window exactly as it must be, with the record that
 * the start script leaves after a complete load.
 */
#include "window.h"

/* FIXED: this value. SAME: any value, but always the same one. SHOWN: may
 * change, the changes are counted. CLOCK: counts milliseconds. */
enum kind { FIXED, SAME, SHOWN, CLOCK };

static const struct {
	int map;
	unsigned int offset;
	const char *name;
	enum kind kind;
	uint32_t value;
} regs[] = {
	{ CHI, 0x000, "CHI_ID", FIXED, 0x43480200 },
	{ CHI, 0x004, "CHI_HOST", FIXED, 0x00006411 },
	{ CHI, 0x010, "CHI_BUILD_LO", SAME, 0 },
	{ CHI, 0x014, "CHI_BUILD_HI", SAME, 0 },
	{ CSR, 0x000, "CSR_ID", FIXED, 0x4d494c4e },
	{ CSR, 0x004, "VERSION", SAME, 0 },
	{ CSR, 0x720, "RST_EPOCH", SAME, 0 },
	{ CSR, 0x110, "MAC_STATUS", SHOWN, 0 },
	{ MBX, 0x010, "NOW_MS", CLOCK, 0 },
};
#define REGS (sizeof(regs) / sizeof(regs[0]))

static const volatile uint8_t *window[MAPS];
static uint32_t last[REGS];
static unsigned long changes, reads;
static const char *volatile reading = "nothing";

/* A bus error comes as a signal. What the last output says counts, so it is
 * written directly. */
static void bus_error(int number)
{
	static const char text[] = "\nSTOP: bus error while reading ";
	const char *name = reading;

	(void)number;
	if (write(STDOUT_FILENO, text, sizeof(text) - 1) < 0 ||
	    write(STDOUT_FILENO, name, strlen(name)) < 0 ||
	    write(STDOUT_FILENO, "\n", 1) < 0)
		_exit(3);
	_exit(1);
}

static void open_window(void)
{
	char path[512], text[32], device[32];
	struct stat about;
	int file;

	snprintf(path, sizeof(path), "%s/dev/uio0", root);
	file = open(path, O_RDONLY | O_CLOEXEC);
	if (file < 0 || fstat(file, &about))
		stop("%s: %s", path, strerror(errno));
	if (!*root) {
		snprintf(device, sizeof(device), "%u:%u", major(about.st_rdev), minor(about.st_rdev));
		if (!S_ISCHR(about.st_mode) || get(text, sizeof(text), "dev") < 1 || strcmp(text, device))
			stop("%s is not the device that was checked", path);
	}
	for (int i = 0; i < MAPS; i++) {
		void *at = mmap(NULL, maps[i].size, PROT_READ, MAP_SHARED, file, i * sysconf(_SC_PAGESIZE));

		if (at == MAP_FAILED)
			stop("map%d cannot be mapped: %s", i, strerror(errno));
		window[i] = at;
	}
}

static uint32_t read_reg(unsigned int i)
{
	reading = regs[i].name;
	reads++;
	return *(const volatile uint32_t *)(window[regs[i].map] + regs[i].offset);
}

/* One read after the first round: compare it with the one before */
static void read_again(unsigned int i)
{
	uint32_t value = read_reg(i);

	if (regs[i].kind == CLOCK) {
		if ((int32_t)(value - last[i]) < 0)
			stop("NOW_MS went backwards, %u to %u", last[i], value);
	} else if (value != last[i]) {
		if (regs[i].kind != SHOWN)
			stop("%s changed, 0x%08x to 0x%08x", regs[i].name, last[i], value);
		changes++;
		printf("%s changed, 0x%08x to 0x%08x\n", regs[i].name, last[i], value);
	}
	last[i] = value;
}

static double seconds(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC_RAW, &now);
	return now.tv_sec + now.tv_nsec * 1e-9;
}

static void first_round(void)
{
	for (unsigned int i = 0; i < REGS; i++) {
		/* On the wire before the read: if the ARM hangs, this is the last line */
		printf("read %s+0x%03x %s ", maps[regs[i].map].name, regs[i].offset, regs[i].name);
		fflush(stdout);
		tcdrain(STDOUT_FILENO);
		last[i] = read_reg(i);
		printf("0x%08x\n", last[i]);
		if (regs[i].kind == FIXED && last[i] != regs[i].value)
			stop("%s is 0x%08x, not 0x%08x", regs[i].name, last[i], regs[i].value);
	}
}

/* NOW_MS against the ARM's clock, one look each second */
static void compare_clocks(unsigned long wanted)
{
	const unsigned int clock = REGS - 1;
	double begin, passed, off;
	uint32_t first, before;

	read_again(clock);
	begin = seconds();
	first = last[clock];
	for (unsigned long second = 1; second <= wanted; second++) {
		before = last[clock];
		while (seconds() < begin + second)
			usleep(1000);
		for (unsigned int i = 0; i < REGS; i++)
			read_again(i);
		passed = seconds() - begin;
		if (last[clock] == before)
			stop("NOW_MS stands still at %u", before);
	}
	off = (uint32_t)(last[clock] - first) - passed * 1000;
	printf("NOW_MS %u in %.3f s, off by %.1f ms\n", last[clock] - first, passed, off);
	if (off < 0)
		off = -off;
	if (off > passed + 2) /* 0.1 %, and 2 ms because it counts whole ones */
		stop("NOW_MS and the ARM's clock differ by more than 0.1 %%");
}

static void many_reads(unsigned long wanted)
{
	double begin = seconds(), before = begin, now = begin, slowest = 0;
	unsigned int slow = 0;

	for (unsigned long n = 0; n < wanted; n++) {
		read_again(n % REGS);
		now = seconds();
		if (now - before > slowest) {
			slowest = now - before;
			slow = n % REGS;
		}
		before = now;
	}
	printf("%lu reads in turn in %.1f s, slowest %.3f ms (%s), other work of Linux included\n",
	       wanted, now - begin, slowest * 1e3, regs[slow].name);
}

static unsigned long count(const char *text)
{
	char *rest;
	unsigned long value = strtoul(text, &rest, 10);

	if (*text < '0' || *text > '9' || *rest || !value)
		stop("'%s' is no number above 0", text);
	return value;
}

int main(int argc, char **argv)
{
	unsigned long time = 60, turns = 1000000, events;
	uint32_t crc, size;
	int option;

	while ((option = getopt(argc, argv, "t:n:r:")) != -1) {
		if (option == 't')
			time = count(optarg);
		else if (option == 'n')
			turns = count(optarg);
		else if (option == 'r')
			root = optarg;
		else
			stop("usage: milan-window [-t seconds] [-n reads] [-r folder]");
	}
	signal(SIGBUS, bus_error);
	check_maps();
	crc = cell("fabric-crc32");
	size = cell("fabric-size");
	if (!size)
		stop("the record says that the fabric file was empty");
	events = number("event", 0);
	open_window();

	first_round();
	printf("CHI_BUILD 0x%08x%08x%s\n", last[3], last[2], last[3] | last[2] ? "" : ": the fabric does not say which build it is");
	printf("fabric file that U-Boot loaded: crc32 %08x, %u bytes\n", crc, size);
	printf("CHI_BUILD and this file are not bound to each other: nothing here proves that the running fabric is this file\n");

	compare_clocks(time);
	many_reads(turns);
	for (unsigned int i = 0; i < REGS; i++)
		read_again(i);
	printf("MAC_STATUS changes %lu\n", changes);
	if (number("event", 0) != events)
		stop("an interrupt came, but every mask of the fabric should be 0");
	printf("interrupts 0\n");
	end(0, "GOOD", "%lu s, %lu reads, none wrong%s", time, reads, *root ? " (test files, not a fabric)" : "");
}
