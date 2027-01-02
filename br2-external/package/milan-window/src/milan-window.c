// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * milan-window: the ARM reads the fabric's register window and says whether
 * it is right. It only reads: the device file is opened and mapped read only,
 * and the interrupt is never switched on by it. See README-FABRIC.md.
 *
 * usage: milan-window [-t seconds] [-n reads]
 *   -t  how long NOW_MS is compared with the ARM's clock (60)
 *   -n  reads in turn after that (1000000)
 *
 * Exit code: 0 GOOD; 1 STOP, something is not right; 2 NO WINDOW, nothing was
 * read; 3 no output possible; 64 wrong options. Without one of these words as the last line there is no verdict.
 *
 * An access without a fabric behind it hangs the ARM. So nothing is read
 * before Linux shows the window exactly as it must be, with the record that
 * the start script leaves after a complete load.
 */
#include "window.h"

/* FIXED: this value. SAME: any value, but always the same one. SHOWN: may
 * change, the changes are counted. CLOCK: counts milliseconds. */
enum kind { FIXED, SAME, SHOWN, CLOCK };
enum { CHI_ID, CHI_HOST, BUILD_LO, BUILD_HI, CSR_ID, VERSION, RST_EPOCH, MAC_STATUS, NOW_MS, REGS };

static const struct {
	int map;
	unsigned int offset;
	const char *name;
	enum kind kind;
	uint32_t value;
} regs[REGS] = {
	[CHI_ID] = { CHI, 0x000, "CHI_ID", FIXED, 0x43480200 },
	[CHI_HOST] = { CHI, 0x004, "CHI_HOST", FIXED, 0x00006411 },
	[BUILD_LO] = { CHI, 0x010, "CHI_BUILD_LO", SAME, 0 },
	[BUILD_HI] = { CHI, 0x014, "CHI_BUILD_HI", SAME, 0 },
	[CSR_ID] = { CSR, 0x000, "CSR_ID", FIXED, 0x4d494c4e },
	[VERSION] = { CSR, 0x004, "VERSION", SAME, 0 },
	[RST_EPOCH] = { CSR, 0x720, "RST_EPOCH", SAME, 0 },
	[MAC_STATUS] = { CSR, 0x110, "MAC_STATUS", SHOWN, 0 },
	[NOW_MS] = { MBX, 0x010, "NOW_MS", CLOCK, 0 },
};

static const volatile uint8_t *window[MAPS];
static uint32_t last[REGS];
static unsigned long changes, reads;
static const char *volatile reading = "nothing";

/* It writes nothing */
static void undo(void)
{
}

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
		_exit(NO_OUTPUT);
	_exit(STOPPED);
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
	double begin, passed, off;
	uint32_t first, before;

	read_again(NOW_MS);
	begin = seconds();
	first = last[NOW_MS];
	for (unsigned long second = 1; second <= wanted; second++) {
		before = last[NOW_MS];
		while (seconds() < begin + second)
			usleep(1000);
		for (unsigned int i = 0; i < REGS; i++)
			read_again(i);
		passed = seconds() - begin;
		if (last[NOW_MS] == before)
			stop("NOW_MS stands still at %u", before);
	}
	off = (uint32_t)(last[NOW_MS] - first) - passed * 1000;
	printf("NOW_MS %u in %.3f s, off by %.1f ms\n", last[NOW_MS] - first, passed, off);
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

int main(int argc, char **argv)
{
	unsigned long time = 60, turns = 1000000, events;
	int option;

	while ((option = getopt(argc, argv, "t:n:" TEST_OPTION)) != -1) {
		if (option == 't')
			time = count(optarg);
		else if (option == 'n')
			turns = count(optarg);
#ifdef TEST_FOLDER
		else if (option == 'r')
			root = optarg;
#endif
		else
			end(WRONG_USE, "STOP", "usage: milan-window [-t seconds] [-n reads]");
	}
	signal(SIGBUS, bus_error);
	check_maps();
	check_record();
	events = number("event", 0);
	open_window();

	first_round();
	printf("CHI_BUILD 0x%08x%08x%s\n", last[BUILD_HI], last[BUILD_LO],
	       last[BUILD_HI] | last[BUILD_LO] ? "" : ": the fabric does not say which build it is");
	printf("fabric file that U-Boot loaded: crc32 %08x, %u bytes\n", loaded.crc32, loaded.size);
	printf("CHI_BUILD and this file are not bound to each other: nothing here proves that the running fabric is this file\n");

	compare_clocks(time);
	many_reads(turns);
	for (unsigned int i = 0; i < REGS; i++)
		read_again(i);
	printf("MAC_STATUS changes %lu\n", changes);
	if (number("event", 0) != events)
		stop("an interrupt came, but every mask of the fabric should be 0");
	printf("interrupts 0\n");
	end(ALL_GOOD, "GOOD", "%lu s, %lu reads, none wrong%s", time, reads, *root ? " (test files, not a fabric)" : "");
}
