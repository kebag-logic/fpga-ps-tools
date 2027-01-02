// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The fabric's event ring, tick and interrupt line, and Linux's UIO device,
 * as a model around milan-irq.c. See test_milan_irq.py, which compiles it.
 *
 * usage: milan_irq_model folder "fault ..." arguments of milan-irq
 *
 * Time is the model's own: an access takes 20 us, a wait takes what it waits
 * for. So every run is the same. The program runs in a child; the model's
 * state is shared, and after the child's end the parent judges what is left.
 * With -DMBX_MODEL the mailbox is the bus layer's own model, mbx_model.c.
 * With -DREAL_UIO the device and the interrupt are Linux's own, on an ARM in
 * QEMU: "LINE 1" or "LINE 0" asks whoever holds the console to move QEMU's
 * interrupt input, and an Enter says that it is done. The folder is then "".
 * See test_milan_irq_qemu.py.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

enum { M_CSR, M_MBX, M_CHI };
enum { STORES = 4096 };

static struct model {
	/* the program's traces */
	int stores, loads, calls, wrong_store, reload, uio_file;
	struct { int map; uint32_t offset, value; } store[STORES];
	uint32_t head_read;
	int head_fresh;
	/* the fabric */
	uint64_t us;
	uint32_t chi_enable;
	int stuck_high, served, taken, slow, late;
#ifdef MBX_MODEL
	uint32_t ms_bias;
#else
	uint32_t irq_enable, tick_ctl, now_ms, ring[64], divider, count;
	uint16_t head, tail, seq;
	uint8_t held[64];
	int held_n;
#endif
	/* Linux */
	int armed, told;
	uint32_t uio_count, uio_read, linux_count;
	uint64_t alarm;		/* when SIGALRM comes, in us; 0 never */
} *m;

static const char *faults = "";

/* "name" or "name=number" among the planted faults */
static int fault(const char *name, long *value)
{
	size_t length = strlen(name);

	for (const char *at = faults; (at = strstr(at, name)); at += length)
		if ((at == faults || at[-1] == ' ') && (!at[length] || at[length] == ' ' || at[length] == '=')) {
			if (value)
				*value = at[length] == '=' ? strtol(at + length + 1, NULL, 0) : 0;
			return 1;
		}
	return 0;
}

static int fault_is(const char *name, long wanted)
{
	long value;

	return fault(name, &value) && value == wanted;
}

#ifdef MBX_MODEL
#include "mbx_model.c"
static struct mbx_model *box;

static void box_event(int type)
{
	if (type == 2)
		mbx_model_set_link(box, 0, !(m->ms_bias++ & 1));
	else if (type == 3)
		mbx_model_gm_change(box, 0, 0x1234, 0);
	else if (type == 5)
		mbx_model_face_event(box, 0, MBX_MODEL_EV_COUNTERS, 5, 0);
	else if (type == 6)
		mbx_model_face_event(box, 0, MBX_MODEL_EV_AVB, 9, 0);
	else if (type == 7)
		mbx_model_face_event(box, 0, MBX_MODEL_EV_ASP, 9, 0);
	else
		mbx_model_face_event(box, 0, MBX_MODEL_EV_AMAP, 5, 0);
}
static void box_reset(void) { mbx_model_reset(box); mbx_model_advance_ms(box, 5000); }
static uint32_t box_read(uint32_t offset) { return mbx_model_read(box, offset); }
static void box_write(uint32_t offset, uint32_t value) { mbx_model_write(box, offset, value, 15); }
static int box_irq(void) { return mbx_model_irq(box); }
static void box_ms(void) { mbx_model_advance_ms(box, 1); }
#else
static void box_post(void)
{
	while ((m->held_n || m->count) && (uint16_t)(m->head - m->tail) <= 60) {
		int type = m->held_n ? m->held[0] : 4;
		uint32_t *to = &m->ring[m->head % 64];

		if (m->held_n)
			memmove(m->held, m->held + 1, --m->held_n);
		if (fault_is("gap", m->seq))
			m->seq++;
		to[0] = (uint32_t)m->seq++ << 16 | type;
		to[1] = type == 4 ? m->count : 0;
		to[2] = 0;
		to[3] = m->now_ms;
		if (type == 4) {
			m->count = 0;
			if (fault("wrong-count", NULL))
				to[1]++;
			if (fault_is("wrong-time", m->seq - 1))
				to[3]++;
		}
		m->head += 4;
	}
}
static void box_event(int type)
{
	if (m->held_n < 64)
		m->held[m->held_n++] = type;
	box_post();
}
static void box_reset(void) { m->now_ms = 5000; }
static uint32_t box_read(uint32_t offset)
{
	if (offset >= 0x400 && offset < 0x500)
		return m->ring[(offset - 0x400) / 4];
	switch (offset) {
	case 0x000: return 0x4d420205;
	case 0x004: return 0x00061015;
	case 0x008: return 0x80000000 | (m->head != m->tail) << 8;
	case 0x00c: return m->irq_enable;
	case 0x010: return m->now_ms;
	case 0x018: return m->tick_ctl;
	case 0x060: return m->head;
	case 0x064: return m->tail;
	}
	return 0;
}
static void box_write(uint32_t offset, uint32_t value)
{
	if (offset == 0x00c)
		m->irq_enable = value;
	if (offset == 0x018 && !(m->tick_ctl = value & 1))
		m->divider = m->count = 0;
	if (offset == 0x064)
		m->tail = value;
	box_post();
}
static int box_irq(void) { return m->head != m->tail && m->irq_enable & 0x100; }
static void box_ms(void)
{
	m->now_ms++;
	if (m->tick_ctl && ++m->divider >= 10) {
		m->divider = 0;
		m->count++;
	}
	box_post();
}
#endif

static int line(void)
{
	return (box_irq() && m->chi_enable) || m->stuck_high;
}

/* uio_pdrv_genirq: an interrupt is masked by its own handler, a write of 1 to
 * the device takes the mask away */
static void linux_step(void)
{
	long value;

#ifdef REAL_UIO
	if (line() != m->told) {
		char answer;

		m->told = line();
		printf("\nLINE %d\n", m->told);
		fflush(stdout);
		if (read(STDIN_FILENO, &answer, 1) != 1)
			abort();
		usleep(20000);
	}
	return;
#endif
	if (m->armed && line() && !fault("no-interrupt", NULL)) {
		m->armed = 0;
		m->uio_count++;
		m->linux_count++;
		if (fault_is("lost-count", m->uio_count))
			m->linux_count++;
		if (fault_is("double", m->uio_count))
			m->uio_count++;
	}
	if ((fault("ghost", &value) && m->stores >= value) || (fault("ghost-ms", &value) && m->us / 1000 >= (uint64_t)value)) {
		m->uio_count++;		/* an interrupt without a source */
		m->linux_count++;
		m->armed = 0;
		faults = "";
	}
}

/* From one millisecond to the next: nothing happens in between */
static void pass(uint64_t us)
{
	long value;

	while (us) {
		uint64_t step = 1000 - m->us % 1000;

		if (step > us)
			step = us;
		us -= step;
		m->us += step;
		if (m->us % 1000)
			continue;
		box_ms();
		if (fault("foreign", &value) && m->us / 1000 % value == 0)
			box_event(m->us / 1000 / value % 2 ? 5 : 6);
		linux_step();
		if (m->alarm && m->us >= m->alarm) {
			m->alarm = 0;
			kill(getpid(), SIGALRM);
		}
	}
	linux_step();
}

static void hit(const char *where, int number)
{
	long value, signal = SIGTERM;

	fault("signal", &signal);
	if (fault(where, &value) && value == number)
		kill(getpid(), signal);	/* raise() refuses the C library's own */
}

/* Where the program's pointer points to: the "window" is a folder's file */
static uint8_t *bases[3];
static int locate(const volatile void *at, uint32_t *offset)
{
	for (int i = 0; i < 3; i++)
		if ((const uint8_t *)at >= bases[i] && (const uint8_t *)at < bases[i] + 4096) {
			*offset = (const uint8_t *)at - bases[i];
			return i;
		}
	abort();
}

static uint32_t model_load(const volatile void *at)
{
	uint32_t offset, value = 0;
	long planted;
	int map = locate(at, &offset);
	char name[32];

	pass(20);
	hit("at-load", ++m->loads);
	if (map == M_MBX)
		value = box_read(offset);
	else if (map == M_CHI)
		value = offset == 0 ? 0x43480200 : offset == 4 ? 0x6411 : offset == 0x20 ? (uint32_t)line() :
			offset == 0x24 ? m->chi_enable : 0;
	else
		value = offset == 0 ? 0x4d494c4e : offset == 4 ? 0x30060 : offset == 0x720 ? 1 :
			offset == 0x110 ? 0xd : 0;
	snprintf(name, sizeof(name), "%s+%03x", map == M_MBX ? "mbx" : map == M_CHI ? "chi" : "csr", offset);
	if (fault(name, &planted))
		value = planted;
	if (fault("moves", &planted) && planted == (long)((uint32_t)map << 12 | offset) && m->served)
		value++;
	if (map == M_MBX && offset == 0x60) {
		m->head_read = value;
		m->head_fresh = 1;
	}
	/* Once, in the first interrupt after the first W6, 10 ms pass behind this read */
	if (fault("slow-read", &planted) && map == M_MBX && offset == planted && m->taken && !m->slow++)
		pass(10000);
	return value;
}

/* The list once more, written from the table in README-FABRIC.md and not from the program */
static int right_store(int map, uint32_t offset, uint32_t value)
{
	if (map == M_MBX && offset == 0x064)
		return m->head_fresh && value == m->head_read;
	if (map == M_MBX && offset == 0x00c)
		return value == 0x100 || value == 0;
	if ((map == M_MBX && offset == 0x018) || (map == M_CHI && offset == 0x024))
		return value < 2;
	return 0;
}

static void model_store(volatile void *at, uint32_t value)
{
	uint32_t offset;
	int map = locate(at, &offset);
	long planted;

	/* Once, before a W6 that serves two records or more: the program is away */
	if (fault("late-w6", &planted) && map == M_MBX && offset == 0x64 && box_read(0x18) &&
	    (uint16_t)(value - box_read(0x64)) >= 8 && !m->late++)
		pass(planted * 1000);
	pass(20);
	if (m->stores < STORES) {
		m->store[m->stores].map = map;
		m->store[m->stores].offset = offset;
		m->store[m->stores].value = value;
	}
	m->stores++;
	if (!right_store(map, offset, value))
		m->wrong_store++;
	if (map == M_MBX && offset == 0x64)
		m->head_fresh = 0;
	if (map == M_CHI && offset == 0x28)
		m->reload++;
	if (fault("ignored", &planted) && planted == (long)((uint32_t)map << 12 | offset))
		;
	else if (fault("keeps", &planted) && planted == (long)((uint32_t)map << 12 | offset) && !value)
		;
	else if (map == M_MBX)
		box_write(offset, value);
	else if (map == M_CHI && offset == 0x24)
		m->chi_enable = value & 1;
	if (map == M_CHI && offset == 0x24 && value && fault("posts-w4", &planted))
		box_event(planted);
	/* The first W6: the first EVT_TAIL after the tick went on */
	if (map == M_MBX && offset == 0x64 && box_read(0x18) && !m->served++) {
		if (fault("posts-w6", &planted))
			box_event(planted);
		m->stuck_high = fault("stuck-high", NULL);
	}
	linux_step();
	hit("at-store", m->stores);
}

/* The system calls: the model's for the device, the real ones for the rest */
static void *model_mmap(void *to, size_t size, int prot, int flags, int file, off_t at)
{
	uint8_t *got = mmap(to, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

#ifdef REAL_UIO
	if (mmap(NULL, size, prot, flags, file, at) == MAP_FAILED)
		return MAP_FAILED;
#endif
	(void)flags;
	m->uio_file = file;
	bases[at / sysconf(_SC_PAGESIZE)] = got;
	if (at == 0 && prot & PROT_WRITE)
		m->wrong_store++;
	return got;
}

static ssize_t model_read(int file, void *to, size_t size)
{
	if (file != m->uio_file)
		return read(file, to, size);
	hit("at-call", ++m->calls);
#ifdef REAL_UIO
	return read(file, to, size);
#endif
	if (size != 4)
		return errno = EINVAL, -1;
	memcpy(to, &m->uio_count, 4);
	m->uio_read = m->uio_count;
	m->taken = m->served;
	return 4;
}

static ssize_t model_write(int file, const void *from, size_t size)
{
	if (file != m->uio_file)
		return write(file, from, size);
	hit("at-call", ++m->calls);
#ifdef REAL_UIO
	return write(file, from, size);
#endif
	if (size != 4 || *(const int32_t *)from != 1)
		return errno = EINVAL, -1;
	m->armed = 1;
	linux_step();
	return 4;
}

static int model_poll(struct pollfd *wait, nfds_t n, int ms)
{
	uint64_t until = m->us + (uint64_t)ms * 1000;
	long value;

	(void)n;
	hit("at-call", ++m->calls);
	if (fault("stuck", NULL) && box_read(0x18) & 1)
		until += 100000000;	/* poll() does not keep its time while the tick is on */
	linux_step();
#ifdef REAL_UIO
	for (;;) {
		int ready = poll(wait, n, 0);

		if (ready || m->us >= until)
			return ready;
		pass(1000 - m->us % 1000);
	}
#endif
	while (m->uio_count == m->uio_read && m->us < until)
		pass(1000 - m->us % 1000);
	if (m->uio_count == m->uio_read)
		return 0;
	pass(60);
	if (fault("asleep", &value) && m->uio_count == 6)
		pass(value * 1000);
	wait->revents = POLLIN;
	return 1;
}

#ifndef REAL_UIO
static unsigned int model_alarm(unsigned int seconds)
{
	m->alarm = m->us + seconds * UINT64_C(1000000);
	return 0;
}
#define alarm(...) model_alarm(__VA_ARGS__)
#endif

/* Linux's files that change while the program runs */
static void model_files(const char *root)
{
	char path[512];
	FILE *file;

#ifdef REAL_UIO
	return;
#endif
	snprintf(path, sizeof(path), "%s/sys/class/uio/uio0/event", root);
	if ((file = fopen(path, "w"))) {
		fprintf(file, "%u\n", m->uio_count + (m->stores && fault("event-more", NULL)));
		fclose(file);
	}
	snprintf(path, sizeof(path), "%s/proc/interrupts", root);
	unlink(path);
	if (!fault("no-line", NULL) && (file = fopen(path, "w"))) {
		fprintf(file, "           CPU0       CPU1\n 29:       1000       2000 GIC-0  29 Level     twd\n"
			" 38: %10u %10u GIC-0  61 Level     milan-chi@90000000\n", m->linux_count, 7);
		fclose(file);
	}
}

static const char *folder;
static FILE *model_fopen(const char *path, const char *mode)
{
	model_files(folder);
	return fopen(path, mode);
}
static int model_open(const char *path, int flags)
{
	model_files(folder);
	return open(path, flags);
}

#define LOAD(at) model_load(at)
#define STORE(at, value) model_store(at, value)
#define mmap(...) model_mmap(__VA_ARGS__)
#define read(...) model_read(__VA_ARGS__)
#define write(...) model_write(__VA_ARGS__)
#define poll(...) model_poll(__VA_ARGS__)
#define fopen(...) model_fopen(__VA_ARGS__)
#define open(...) model_open(__VA_ARGS__)
#define main program_main
#include PROGRAM
#undef main
#undef mmap
#undef read
#undef write
#undef poll
#undef fopen
#undef open

static int child(int argc, char **argv)
{
	int status;
	pid_t pid;

	m->uio_file = -1;
	m->uio_read = m->uio_count;
	m->alarm = 0;
	pid = fork();

	if (!pid) {
		optind = 1;
		exit(program_main(argc, argv));
	}
	waitpid(pid, &status, 0);
	return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
}

static void tell_state(const char *when, int code)
{
	int on = (box_read(0x18) & 1) || m->chi_enable || box_read(0xc);

#ifdef REAL_UIO
	FILE *file = fopen("/sys/class/uio/uio0/event", "r");
	unsigned int count = 0;

	if (!file || fscanf(file, "%u", &count) != 1)
		abort();
	fclose(file);
	m->uio_count = count;
	printf("MODEL /dev/uio0 counts %u\n", count);
#endif
	printf("MODEL %s: code %d, stores %d, wrong %d, reload %d, sources %s, line %s, ring %s, interrupts %u, 61 %s\n", when,
	       code, m->stores, m->wrong_store, m->reload, on ? "ON" : "off", line() ? "HIGH" : "low",
	       box_read(0x60) == box_read(0x64) ? "empty" : "NOT EMPTY", m->uio_count - 5, m->armed ? "armed" : "masked");
	fflush(stdout);
}

int main(int argc, char **argv)
{
	char *args[8] = { argv[0], "-r", argv[1] };
	int n = 3, code;
	long value;

	m = mmap(NULL, sizeof(*m), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
#ifdef MBX_MODEL
	box = mmap(NULL, sizeof(*box), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
#endif
	folder = argv[1];
	faults = argv[2];
	for (int i = 3; i < argc && n < 7; i++)
		args[n++] = argv[i];
	m->uio_count = 5;
	m->linux_count = 5;
	m->armed = !fault("masked", NULL);
	box_reset();
	/* What was posted since the load: the ring is full, and more is held back */
	for (int i = 0; i < (fault("quiet", NULL) ? 0 : 40); i++)
		if (i % 4 < 3 || i == 3 || fault("counters", NULL))
			box_event(i % 4 == 0 ? 2 : i % 4 == 1 ? 3 : i % 4 == 2 ? 6 : 5);
	if (fault("odd-head", NULL))
#ifdef MBX_MODEL
		return 9;
#else
		m->head += 2;
#endif
	code = child(n, args);
	tell_state("end", code);
	if (fault("trace", NULL))
		printf("MODEL loads %d, calls %d\n", m->loads, m->calls);
	if (fault("trace", NULL))
		for (int i = 0; i < m->stores && i < STORES; i++)
			printf("MODEL store %d: %s+0x%03x = 0x%x\n", i + 1, m->store[i].map == M_MBX ? "mbx" : "chi",
			       m->store[i].offset, m->store[i].value);
	if (fault("signal", &value) && value == SIGKILL) {
		char *clean[] = { argv[0], "-r", argv[1], "-c", NULL };

		pass(1000000);		/* a second in which nobody serves */
		tell_state("after 1 s", code);
		faults = "";
		code = child(4, clean);
		tell_state("cleaned", code);
		char *again[] = { argv[0], "-r", argv[1], "-n", "2", NULL };

		code = child(5, again);
		tell_state("next run", code);
	}
	return 0;
}
