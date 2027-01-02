// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * milan-irq: take interrupts from the fabric in Linux, through /dev/uio0.
 *
 * usage: milan-irq (-n interrupts | -c)
 *
 * The source is the mailbox's tick: while it is on, the fabric puts a TICK
 * record into the event ring every 10 ms and raises interrupt 61. It stays
 * inside the fabric. The program serves each interrupt and takes the sources
 * away again, after every end but SIGKILL. -c does only that last part, for
 * the time after a SIGKILL.
 *
 * It writes few registers, all in put() and way_back(). A write that is not
 * in the list there ends the program before it reaches the fabric.
 *
 * Interrupts that carry a tick are counted up to -n. The datapath may add its
 * own records (stream counters, AVB information) at any time: they are served
 * and counted apart. Every other kind of record ends the run.
 *
 * The last line begins with GOOD, STOP or NO WINDOW (exit code 0, 1 or 2; 3 no
 * output possible, 64 wrong options).
 * As with milan-window, no last line at all means that the ARM hangs. With
 * -n of 10 or less every write is on the wire before it is done.
 */
#include "window.h"
#include <poll.h>
#include <sys/file.h>
#include <sys/syscall.h>

/* The test puts its model of the fabric in place of these two */
#ifndef LOAD
#define LOAD(at) (*(const volatile uint32_t *)(at))
#define STORE(at, value) (*(volatile uint32_t *)(at) = (value))
#endif

/* MAILBOX_CONTRACT.md and CHI_CONTRACT.md in the milan-fpga repository */
enum {
	IRQ_STATUS = 0x008, IRQ_ENABLE = 0x00c, NOW_MS = 0x010, TICK_CTL = 0x018,
	EVT_HEAD = 0x060, EVT_TAIL = 0x064, MBX_BUS_ERR = 0x070, MISMATCH = 0x074,
	RING = 0x400, RING_WORDS = 64, RECORD_WORDS = 4,
	CHI_STATUS = 0x020, CHI_ENABLE = 0x024, CHI_BUS_ERR = 0x034,
	EVT_BIT = 0x100, TICK_MS = 10, MAX = 100, PAGE = 0x1000,
};
enum { TICK = 4, COUNTERS = 5, AVB_INFO = 6, TYPES = 9 };
static const char *const types[TYPES] = {
	"other", "TIMER", "LINK", "GM", "TICK", "COUNTERS_CHANGED", "AVB_INFO_CHANGED",
	"AS_PATH_CHANGED", "AMAP_LIVE_WRITE",
};

/* What may come: anything that was posted since the load; the datapath's own
 * records; ticks too */
enum phase { OLD_RECORDS, TICK_OFF, TICK_ON };

/* What must be there before the first write */
static const struct {
	int map;
	unsigned int offset;
	const char *name;
	uint32_t value;
	int idle;	/* -c only shows it */
} wanted[] = {
	{ CHI, 0x000, "CHI_ID", 0x43480200, 0 },
	{ CHI, 0x004, "CHI_HOST", 0x00006411, 0 },
	{ CSR, 0x000, "CSR_ID", 0x4d494c4e, 0 },
	{ MBX, 0x000, "MBX_ID", 0x4d420205, 0 },
	{ MBX, 0x004, "MBX_CAPS", 0x00061015, 0 },
	{ CHI, CHI_ENABLE, "CHI_IRQ_ENABLE", 0, 1 },
	{ MBX, IRQ_ENABLE, "IRQ_ENABLE", 0, 1 },
	{ MBX, TICK_CTL, "TICK_CTL", 0, 1 },
	{ CHI, CHI_BUS_ERR, "CHI_BUS_ERR", 0, 1 },
	{ MBX, MBX_BUS_ERR, "MBX_BUS_ERR", 0, 1 },
};

/* Shown before and after the run. FILTER_MISMATCH may count, the rest not. */
static const struct {
	int map;
	unsigned int offset;
	const char *name;
} watched[] = {
	{ CSR, 0x004, "VERSION" },
	{ CSR, 0x720, "RST_EPOCH" },
	{ CSR, 0x110, "MAC_STATUS" },
	{ CHI, CHI_BUS_ERR, "CHI_BUS_ERR" },
	{ MBX, MBX_BUS_ERR, "MBX_BUS_ERR" },
	{ MBX, MISMATCH, "FILTER_MISMATCH" },
};
#define COUNT(list) (sizeof(list) / sizeof((list)[0]))

static uint8_t *window[MAPS];
static int device = -1, loud = 1;
static volatile int written;		/* a write may have reached the fabric */
static volatile int touched;		/* ... and the way back was not done since */
static volatile uint32_t head_seen;	/* EVT_HEAD as last read ... */
static volatile int head_fresh;		/* ... and not used for EVT_TAIL yet */
static volatile uint32_t left;		/* words in the ring when the way back began */
static volatile int back;		/* the way back was read back as right */

static unsigned long tally[TYPES], interrupts, tick_sum;
static uint32_t tail, next_seq, tick_ms;
static int know_seq, know_tick;

static void way_back(void);

static void undo(void)
{
	way_back();
	if (written)
		printf("way back: %s, %u records were left in the ring\n",
		       back ? "sources off, line low" : "NOT RIGHT", left / RECORD_WORDS);
}

static uint32_t look(int map, unsigned int offset)
{
	return LOAD(window[map] + offset);
}

static uint32_t look_head(void)
{
	head_seen = look(MBX, EVT_HEAD);
	head_fresh = 1;
	return head_seen;
}

/* The only place that writes to the fabric. CHI_RELOAD (chi+0x028) is not in
 * the list. Each write is one aligned store of 32 bits, so the one to
 * chi+0x024 cannot reach it either. */
static void put(int map, unsigned int offset, uint32_t value)
{
	static const struct {
		int map;
		unsigned int offset;
		uint32_t value;
	} allowed[] = {
		{ MBX, IRQ_ENABLE, EVT_BIT }, { MBX, IRQ_ENABLE, 0 },
		{ CHI, CHI_ENABLE, 1 }, { CHI, CHI_ENABLE, 0 },
		{ MBX, TICK_CTL, 1 }, { MBX, TICK_CTL, 0 },
	};
	int good = 0;

	if (map == MBX && offset == EVT_TAIL) {
		good = head_fresh && value == head_seen;
		head_fresh = 0;
	} else {
		for (unsigned int i = 0; i < COUNT(allowed); i++)
			good |= map == allowed[i].map && offset == allowed[i].offset && value == allowed[i].value;
	}
	if (!good)
		stop("write of 0x%08x to %s+0x%03x is not in the list, it was not done", value, maps[map].name, offset);
	written = touched = 1;
	STORE(window[map] + offset, value);
}

/* Two steps of NOW_MS: time for the fabric to post what the full ring held
 * back. It ends also if NOW_MS stands still. */
static void wait_2ms(void)
{
	uint32_t begin = look(MBX, NOW_MS);

	for (int i = 0; i < 100000 && look(MBX, NOW_MS) - begin < 2; i++)
		;
}

/* Every put() here is in its list. One that is not would call stop(), and that
 * comes back here without an end.
 *
 * W8 to W11: sources off, ring empty. Runs in a signal handler too: nothing
 * but loads and stores. Running it twice does no harm. */
static void way_back(void)
{
	if (!touched)
		return;
	back = 0;
	put(MBX, TICK_CTL, 0);
	left = (look_head() - look(MBX, EVT_TAIL)) & 0xffff;
	put(CHI, CHI_ENABLE, 0);
	put(MBX, IRQ_ENABLE, 0);
	for (int i = 0; i < 20; i++) {
		put(MBX, EVT_TAIL, look_head());
		wait_2ms();
		if (look_head() == look(MBX, EVT_TAIL))
			break;
	}
	back = !look(MBX, TICK_CTL) && !look(CHI, CHI_ENABLE) && !look(MBX, IRQ_ENABLE) &&
	       !(look(CHI, CHI_STATUS) & 1);
	touched = !back;
}

/* Any end from outside, a bus error, and the alarm that ends a stuck run */
static void signalled(int number)
{
	char text[48] = "\nSTOP: signal 00, way back not right\n";

	way_back();
	text[14] += number / 10;
	text[15] += number % 10;
	if (!written)
		strcpy(text + 16, ", nothing was written\n");
	else if (back)
		strcpy(text + 16, ", way back done\n");
	if (write(STDOUT_FILENO, text, strlen(text)) < 0)
		_exit(NO_OUTPUT);
	_exit(STOPPED);
}

/* Every signal that would end the program. The C library keeps the first
 * real-time ones for itself and lets nobody catch them: those are held off. */
static void catch_signals(void)
{
	struct sigaction action = { .sa_handler = signalled };
	uint64_t kept = 0;	/* the kernel's own form of a set: bit 0 is signal 1 */

	sigfillset(&action.sa_mask);
	for (int i = 1; i <= SIGRTMAX; i++) {
		if (i == SIGKILL || i == SIGSTOP || i == SIGCHLD || i == SIGCONT || i == SIGURG || i == SIGWINCH)
			continue;
		if (sigaction(i, &action, NULL))
			kept |= UINT64_C(1) << (i - 1);
	}
	if (syscall(SYS_rt_sigprocmask, SIG_BLOCK, &kept, NULL, sizeof(kept)))
		stop("signals cannot be held off: %s", strerror(errno));
}

/* A write of the sequence: said before, done, read back */
static void say(const char *step, int map, unsigned int offset, const char *name, uint32_t value)
{
	if (!loud)
		return;
	printf("%s %s+0x%03x %s = 0x%08x\n", step, maps[map].name, offset, name, value);
	fflush(stdout);
	tcdrain(STDOUT_FILENO);
}

static void set(const char *step, int map, unsigned int offset, const char *name, uint32_t value)
{
	uint32_t now;

	say(step, map, offset, name, value);
	put(map, offset, value);
	now = look(map, offset);
	if (now != value)
		stop("%s reads 0x%08x after the write of 0x%08x", name, now, value);
}

static void open_window(void)
{
	char path[512], text[32], numbers[32];
	struct stat about;

	snprintf(path, sizeof(path), "%s/dev/uio0", root);
	device = open(path, O_RDWR | O_CLOEXEC);
	if (device < 0 || fstat(device, &about))
		stop("%s: %s", path, strerror(errno));
	if (!*root) {
		snprintf(numbers, sizeof(numbers), "%u:%u", major(about.st_rdev), minor(about.st_rdev));
		if (!S_ISCHR(about.st_mode) || get(text, sizeof(text), "dev") < 1 || strcmp(text, numbers))
			stop("%s is not the device that was checked", path);
	}
	if (flock(device, LOCK_EX | LOCK_NB))
		stop("another milan-irq is running");
	/* One page of each map holds all that is used. Of csr nothing is written. */
	for (int i = 0; i < MAPS; i++) {
		void *at = mmap(NULL, PAGE, i == CSR ? PROT_READ : PROT_READ | PROT_WRITE, MAP_SHARED, device,
				i * sysconf(_SC_PAGESIZE));

		if (at == MAP_FAILED)
			stop("map%d cannot be mapped: %s", i, strerror(errno));
		window[i] = at;
	}
}

static void check_registers(int clean)
{
	for (unsigned int i = 0; i < COUNT(wanted); i++) {
		uint32_t value;

		/* On the wire before the read: if the ARM hangs, this is the last line */
		printf("read %s+0x%03x %s ", maps[wanted[i].map].name, wanted[i].offset, wanted[i].name);
		fflush(stdout);
		tcdrain(STDOUT_FILENO);
		value = look(wanted[i].map, wanted[i].offset);
		printf("0x%08x\n", value);
		if (value != wanted[i].value && !(clean && wanted[i].idle))
			stop("%s is 0x%08x, not 0x%08x", wanted[i].name, value, wanted[i].value);
	}
}

static void show_watched(const char *when, uint32_t *values)
{
	for (unsigned int i = 0; i < COUNT(watched); i++) {
		values[i] = look(watched[i].map, watched[i].offset);
		printf("%s %s 0x%08x\n", when, watched[i].name, values[i]);
	}
	printf("%s IRQ_STATUS 0x%08x CHI_IRQ_STATUS 0x%08x\n", when, look(MBX, IRQ_STATUS), look(CHI, CHI_STATUS));
}

/* Linux's own count of interrupt 61, all CPUs together */
static unsigned long linux_count(void)
{
	char path[512], line[512];
	unsigned long sum = 0;
	int found = 0;
	FILE *file;

	snprintf(path, sizeof(path), "%s/proc/interrupts", root);
	file = fopen(path, "r");
	while (file && fgets(line, sizeof(line), file)) {
		char *at = strchr(line, ':'), *rest;

		if (!strstr(line, "milan-chi") || !at)
			continue;
		found++;
		for (at++;; at = rest) {
			unsigned long value = strtoul(at, &rest, 10);

			if (rest == at || *rest != ' ')
				break;
			sum += value;
		}
	}
	if (file)
		fclose(file);
	if (found != 1)
		stop("/proc/interrupts has %d lines for milan-chi, not 1", found);
	return sum;
}

static void arm(void)
{
	uint32_t one = 1;

	if (write(device, &one, sizeof(one)) != sizeof(one))
		stop("interrupt 61 cannot be armed: %s", strerror(errno));
}

/* 1: an interrupt came, *count is Linux's count of them. 0: none in this time */
static int wait_interrupt(int ms, uint32_t *count)
{
	struct pollfd wait = { .fd = device, .events = POLLIN };
	int ready = poll(&wait, 1, ms);

	if (ready < 0 || (ready && !(wait.revents & POLLIN)))
		stop("waiting for interrupt 61 failed: %s", strerror(errno));
	if (ready && read(device, count, sizeof(*count)) != sizeof(*count))
		stop("the count of interrupt 61 cannot be read: %s", strerror(errno));
	return ready;
}

/* The records from tail to head: count them, check their order and the ticks.
 * Returns the number of ticks, *oldest is the first one's time. */
static unsigned int read_records(uint32_t head, enum phase phase, uint32_t *oldest)
{
	uint32_t words = (head - tail) & 0xffff;
	unsigned int found = 0;

	if (words > RING_WORDS || words % RECORD_WORDS)
		stop("EVT_HEAD 0x%04x does not fit to EVT_TAIL 0x%04x", head, tail);
	for (uint32_t at = tail; words; at += RECORD_WORDS, words -= RECORD_WORDS) {
		unsigned int place = RING + at % RING_WORDS * 4;
		uint32_t first = look(MBX, place), type = first & 0xff, seq = first >> 16;

		if (know_seq && seq != next_seq)
			stop("record with SEQ %u where %u must be", seq, next_seq);
		next_seq = (seq + 1) & 0xffff;
		know_seq = 1;
		tally[type < TYPES ? type : 0]++;
		if (phase == OLD_RECORDS)
			continue;
		if (type != COUNTERS && type != AVB_INFO && (type != TICK || phase != TICK_ON))
			stop("record of type %u (%s) in the run", type, types[type < TYPES ? type : 0]);
		if (type == TICK) {
			uint32_t count = look(MBX, place + 4) & 0xffff, now = look(MBX, place + 12);

			/* Ticks that find no room wait, and come as one record with their number */
			if (count != 1)
				stop("a record for %u ticks: the ring was full, the program was away for 150 ms or more", count);
			if (know_tick && now - tick_ms != TICK_MS)
				stop("tick at %u ms, the one before was at %u ms", now, tick_ms);
			if (!found++)
				*oldest = now;
			tick_sum += count;
			tick_ms = now;
			know_tick = 1;
		}
	}
	return found;
}

/* The ring is served up to head: the line must go low, or there is a new record */
static void serve(const char *step, uint32_t head)
{
	say(step, MBX, EVT_TAIL, "EVT_TAIL", head);
	put(MBX, EVT_TAIL, head);
	tail = look(MBX, EVT_TAIL);
	if (tail != head)
		stop("EVT_TAIL reads 0x%04x after the write of 0x%04x", tail, head);
}

static void check_low(void)
{
	for (int i = 0; i < 100; i++)
		if (!(look(CHI, CHI_STATUS) & 1) || look(MBX, EVT_HEAD) != tail)
			return;
	stop("the line stays high with an empty ring");
}

/* The ring holds what was posted since the load, and the full ring holds back
 * more: empty it until nothing comes any more. */
static void empty_ring(void)
{
	uint32_t head, oldest;
	int rounds = 0;

	tail = look(MBX, EVT_TAIL);
	printf("ring: EVT_HEAD 0x%04x EVT_TAIL 0x%04x\n", look(MBX, EVT_HEAD), tail);
	while (head = look_head(), head != tail || !rounds) {
		if (rounds++ == 20)
			stop("the ring does not get empty");
		read_records(head, OLD_RECORDS, &oldest);
		serve("W2", head);
		wait_2ms();
	}
	for (int i = 0; i < TYPES; i++) {
		if (tally[i])
			printf("ring: %lu x %s\n", tally[i], types[i]);
		tally[i] = 0;
	}
	printf("ring: empty after %d writes of EVT_TAIL\n", rounds);
}

/* One interrupt: what it is for, serve it. 1 if it carried a tick. counted is
 * Linux's count since the start of the run. */
static int take_interrupt(uint32_t counted, enum phase phase, uint32_t *delay)
{
	uint32_t chi = look(CHI, CHI_STATUS), status = look(MBX, IRQ_STATUS);
	uint32_t head, now, oldest = 0;
	unsigned int found;

	interrupts++;
	if (counted != interrupts)
		stop("Linux counts %u interrupts, the program %lu", counted, interrupts);
	/* The head first: a tick that comes after it waits for the next interrupt,
	 * so no tick here is younger than this time */
	head = look_head();
	now = look(MBX, NOW_MS);
	if (head == tail)
		stop("interrupt %lu with an empty ring, CHI_IRQ_STATUS 0x%08x", interrupts, chi);
	if (!(chi & 1) || !(status & EVT_BIT))
		stop("interrupt %lu, but CHI_IRQ_STATUS 0x%08x and IRQ_STATUS 0x%08x", interrupts, chi, status);
	/* A full ring holds ticks back, and their time is no longer the tick's */
	if (((head - tail) & 0xffff) == RING_WORDS)
		stop("the ring was full: the program was away for 150 ms or more");
	found = read_records(head, phase, &oldest);
	serve("W6", head);
	check_low();
	if (!found)
		return 0;
	*delay = now - oldest;
	if (*delay > 1000)
		stop("tick at %u ms, but the program woke at %u ms", oldest, now);
	return 1;
}

static int by_size(const void *one, const void *two)
{
	uint32_t a = *(const uint32_t *)one, b = *(const uint32_t *)two;

	return (a > b) - (a < b);
}

/* What is compared before and after the run */
struct state {
	uint32_t registers[COUNT(watched)];
	uint32_t uio;		/* /dev/uio0's count of interrupt 61 */
	unsigned long kernel;	/* the one in /proc/interrupts */
};

static struct state read_state(const char *when)
{
	struct state now;

	show_watched(when, now.registers);
	now.uio = number("event", 0);
	now.kernel = linux_count();
	return now;
}

/* What the ticks of a run were */
struct ticks {
	unsigned int done;	/* interrupts that carried a tick */
	uint32_t from, earliest, latest;	/* NOW_MS when the tick went on: by the first tick, and as read around W5 */
	uint32_t delays[MAX];
};

/* W1 to W5 */
static void switch_on(uint32_t base, struct ticks *ticks)
{
	uint32_t uio, delay;

	if (loud)
		printf("W1 /dev/uio0 = 1\n");
	arm();
	if (wait_interrupt(100, &uio))
		stop("interrupt 61 came before any source was on");
	empty_ring();
	set("W3", MBX, IRQ_ENABLE, "IRQ_ENABLE", EVT_BIT);
	set("W4", CHI, CHI_ENABLE, "CHI_IRQ_ENABLE", 1);
	/* The datapath may post a record of its own in this short time */
	while (wait_interrupt(0, &uio)) {
		if (interrupts == 10)
			stop("10 interrupts before the tick is on");
		take_interrupt(uio - base, TICK_OFF, &delay);
		arm();
	}
	say("W5", MBX, TICK_CTL, "TICK_CTL", 1);
	ticks->earliest = look(MBX, NOW_MS);
	put(MBX, TICK_CTL, 1);
	if (look(MBX, TICK_CTL) != 1)
		stop("TICK_CTL does not read 1 after the write");
	ticks->latest = look(MBX, NOW_MS);
}

/* W6 and W7, until as many interrupts as wanted have carried a tick */
static void take_ticks(unsigned int wanted_ticks, uint32_t base, struct ticks *ticks)
{
	uint32_t uio, delay;

	for (;;) {
		if (!wait_interrupt(1000, &uio))
			stop("no interrupt in 1 s after %lu, EVT_HEAD 0x%04x EVT_TAIL 0x%04x CHI_IRQ_STATUS 0x%08x",
			     interrupts, look(MBX, EVT_HEAD), tail, look(CHI, CHI_STATUS));
		if (interrupts == 2 * wanted_ticks + 20)
			stop("%lu interrupts for %u ticks", interrupts, ticks->done);
		if (take_interrupt(uio - base, TICK_ON, &delay)) {
			if (!ticks->done) {
				ticks->from = tick_ms - tick_sum * TICK_MS;
				if (ticks->from - ticks->earliest > ticks->latest - ticks->earliest)
					stop("the first tick says that ticks began at %u ms, not %u to %u", ticks->from,
					     ticks->earliest, ticks->latest);
			}
			ticks->delays[ticks->done++] = delay;
		}
		if (loud)
			printf("interrupt %lu, tick %u of %u at %u ms\n", interrupts, ticks->done, wanted_ticks, tick_ms);
		if (ticks->done == wanted_ticks)
			return;
		arm();	/* W7 */
	}
}

/* W8 to W11, then a last second with interrupt 61 armed */
static void switch_off(void)
{
	uint32_t uio;

	if (loud) {
		printf("W8 to W11: TICK_CTL, CHI_IRQ_ENABLE, IRQ_ENABLE = 0, EVT_TAIL = EVT_HEAD\n");
		fflush(stdout);
		tcdrain(STDOUT_FILENO);
	}
	way_back();
	if (!back)
		stop("the way back does not read back as right");
	arm();
	if (wait_interrupt(1000, &uio))
		stop("interrupt 61 came after the sources were off");
}

/* Only prints */
static void report(const struct state *before, const struct state *after, struct ticks *ticks)
{
	uint32_t *delays = ticks->delays;

	printf("records: %lu TICK, %lu COUNTERS_CHANGED, %lu AVB_INFO_CHANGED\n", tally[TICK], tally[COUNTERS], tally[AVB_INFO]);
	printf("interrupts: program %lu, uio %u, /proc/interrupts %lu; %u with a tick, %lu without\n", interrupts,
	       after->uio - before->uio, after->kernel - before->kernel, ticks->done, interrupts - ticks->done);
	printf("ticks: COUNT together %lu, NOW_MS from %u to %u is %u ms\n", tick_sum, ticks->from, tick_ms, tick_ms - ticks->from);
	qsort(delays, ticks->done, sizeof(delays[0]), by_size);
	printf("LOOK delay from tick to program in ms, steps of 1: smallest %u, median %u, largest %u\n", delays[0],
	       delays[ticks->done / 2], delays[ticks->done - 1]);
}

/* Only judges what the run has not judged on its way */
static void judge(const struct state *before, const struct state *after)
{
	if (after->uio - before->uio != interrupts || after->kernel - before->kernel != interrupts)
		stop("the counts of interrupts differ");
	if (tally[TICK] != tick_sum)
		stop("%lu ticks came in %lu records: the ring was full", tick_sum, tally[TICK]);
	for (unsigned int i = 0; i < COUNT(watched); i++)
		if (after->registers[i] != before->registers[i] && watched[i].offset != MISMATCH)
			stop("%s changed, 0x%08x to 0x%08x", watched[i].name, before->registers[i], after->registers[i]);
}

static void run(unsigned int wanted_ticks)
{
	struct state before, after;
	struct ticks ticks = { 0 };

	before = read_state("before");
	printf("before interrupts: uio %u, /proc/interrupts %lu\n", before.uio, before.kernel);
	switch_on(before.uio, &ticks);
	take_ticks(wanted_ticks, before.uio, &ticks);
	switch_off();
	after = read_state("after");
	report(&before, &after, &ticks);
	judge(&before, &after);
}

#define USAGE "usage: milan-irq (-n 1..100 | -c)"

int main(int argc, char **argv)
{
	unsigned long wanted_ticks = 0;
	int clean = 0, option;

	while ((option = getopt(argc, argv, "n:c" TEST_OPTION)) != -1) {
		if (option == 'n')
			wanted_ticks = count(optarg);
		else if (option == 'c')
			clean = 1;
#ifdef TEST_FOLDER
		else if (option == 'r')
			root = optarg;
#endif
		else
			end(WRONG_USE, "STOP", USAGE);
	}
	if (optind != argc || clean == !!wanted_ticks || wanted_ticks > MAX)
		end(WRONG_USE, "STOP", USAGE);

	loud = wanted_ticks <= 10;
	check_maps();
	check_record();
	printf("fabric of %u bytes, crc32 %08x\n", loaded.size, loaded.crc32);
	atexit(way_back);
	catch_signals();
	alarm(30);
	open_window();
	check_registers(clean);
	if (clean) {
		touched = 1;
		way_back();
		if (!back)
			stop("the way back does not read back as right");
		end(ALL_GOOD, "GOOD", "sources off");
	}
	run(wanted_ticks);
	end(ALL_GOOD, "GOOD", "%lu interrupts with a tick, %lu in all", wanted_ticks, interrupts);
	return 0;
}
