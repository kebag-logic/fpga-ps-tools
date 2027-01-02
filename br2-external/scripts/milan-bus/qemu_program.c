// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// qemu_program.c: milan-bus in QEMU, on Linux's own /dev/uio0 and interrupt
// code. Only the loads and stores go to the model: QEMU has no fabric.
//
// usage: qemu_program run | kill-armed | kill-masked | late | spurious | never | rests | second
//
// "LINE 1" or "LINE 0" asks whoever holds QEMU to set interrupt 61, an Enter
// says that it is done. "LATER" asks for it in half a second, without an Enter.

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "fabric_model.h"
#include "priorities.h"
#include "uio.h"

int milan_bus_main(int count, char **text);
const char *__real_uio_open(const struct port **port);

static struct fabric_model *fabric;
static const struct port *linux_port, *model_port;
static int kill_at_arm;		// SIGKILL at this call of arm, counted from 1
static bool kill_behind;	// ... behind it, not before

static void set_line(int level)
{
	char answer;

	printf("\nLINE %d\n", level);
	fflush(stdout);
	if (read(STDIN_FILENO, &answer, 1) != 1)
		abort();
	usleep(2000);	// QEMU's interrupt reaches the handler
}

// Interrupt 61 follows the model's line
static void follow_line(void)
{
	static int told = -1;
	int level = fabric_model_line(fabric);

	if (level != told)
		set_line(level);
	told = level;
}

static uint32_t load(enum block block, uint32_t offset)
{
	return model_port->load(block, offset);
}

static void store(enum block block, uint32_t offset, uint32_t value)
{
	model_port->store(block, offset, value);
	follow_line();
}

static bool arm(void)
{
	static int calls;
	bool here = ++calls == kill_at_arm;

	if (here && !kill_behind)
		raise(SIGKILL);
	bool good = linux_port->arm();
	if (here)
		raise(SIGKILL);
	return good;
}

// The model's time moves in steps of 1 ms while Linux has no interrupt
static enum irq_wait wait_irq(unsigned most_ms)
{
	for (unsigned ms = 0;; ms++) {
		enum irq_wait end = linux_port->wait_irq(0);

		if (end != IRQ_TIMEOUT || ms == most_ms)
			return end;
		fabric_model_advance(fabric, 1);
		follow_line();
	}
}

// The model's clock, so that a run has the same number of ticks each time; the
// sleep is Linux's, and the model's time follows.
static void sleep_us(unsigned us)
{
	linux_port->sleep_us(us);
	model_port->sleep_us(us);
	follow_line();
}

static uint64_t clock_us(void)
{
	return model_port->clock_us();
}

const char *__wrap_uio_open(const struct port **port)
{
	static const struct port mixed = { load, store, arm, wait_irq, clock_us, sleep_us };
	const char *why = __real_uio_open(&linux_port);

	model_port = fabric_model_open(fabric);
	*port = &mixed;
	return why;
}

static long now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static unsigned linux_count(void)
{
	FILE *file = fopen("/sys/class/uio/uio0/event", "r");
	unsigned count;

	if (!file || fscanf(file, "%u", &count) != 1)
		abort();
	fclose(file);
	return count;
}

static void run(const char *name)
{
	char *text[] = { "milan-bus", "--image-without-identity", "--seconds", "1", NULL };
	unsigned before = linux_count();
	int status;
	pid_t child = fork();

	if (!child)
		exit(milan_bus_main(4, text));
	waitpid(child, &status, 0);
	printf("%s: %s %d, Linux counts %u\n", name, WIFEXITED(status) ? "code" : "signal",
	       WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status), linux_count() - before);
}

static void kill_and_run_again(bool behind)
{
	unsigned before;

	kill_at_arm = 5;
	kill_behind = behind;
	run("killed");
	kill_at_arm = 0;
	before = linux_count();
	fabric_model_advance(fabric, 50);	// the tick goes on and holds the line high
	set_line(fabric_model_line(fabric));
	usleep(500000);
	printf("dead: line %d, Linux counts %u\n", fabric_model_line(fabric), linux_count() - before);
	run("again");
}

static void one_wait(const char *name, unsigned most_ms)
{
	static const char *const ends[] = { "came", "time-out", "signal", "broken" };
	const struct port *port;
	const char *why = __real_uio_open(&port);

	if (why) {
		printf("STOP: %s\n", why);
		exit(1);
	}
	set_line(0);
	port->arm();
	port->wait_irq(0);	// what was left
	port->arm();
	if (!strcmp(name, "spurious")) {
		set_line(1);
		set_line(0);
	} else if (!strcmp(name, "late")) {
		printf("\nLATER\n");
		fflush(stdout);
	}
	long began = now_ms();
	enum irq_wait end = port->wait_irq(most_ms);
	printf("first: %s after %ld ms\n", ends[end], now_ms() - began);
	set_line(0);
	began = now_ms();
	end = port->wait_irq(12);	// not armed again: nothing, and for no longer than that
	printf("second: %s after %ld ms\n", ends[end], now_ms() - began);
}

// By the port's own clock and by this file's
static void hundred_rests(void)
{
	const struct port *port;

	if (__real_uio_open(&port))
		abort();
	const long began_ms = now_ms();
	const uint64_t began = port->clock_us();
	for (unsigned i = 0; i < 100; i++)
		port->sleep_us(REST_US);
	const unsigned took = (unsigned)(port->clock_us() - began);
	printf("rests: 100 took %u us, %ld ms\n", took, now_ms() - began_ms);
}

static void second_program(void)
{
	const struct port *port;
	const char *first = __real_uio_open(&port);

	printf("first: %s\n", first ? first : "open");
	fflush(stdout);
	if (!fork()) {
		const char *why = __real_uio_open(&port);
		printf("second: %s\n", why ? why : "open");
		exit(0);
	}
	wait(NULL);
}

int main(int count, char **text)
{
	const char *what = count == 2 ? text[1] : "";

	setvbuf(stdout, NULL, _IOLBF, 0);
	fabric = fabric_model_new();
	if (!strcmp(what, "run"))
		run("run");
	else if (!strncmp(what, "kill-", 5))
		kill_and_run_again(!strcmp(what, "kill-armed"));
	else if (!strcmp(what, "late") || !strcmp(what, "spurious"))
		one_wait(what, 3000);
	else if (!strcmp(what, "never"))
		one_wait(what, 12);
	else if (!strcmp(what, "rests"))
		hundred_rests();
	else if (!strcmp(what, "second"))
		second_program();
	else
		return 2;
	return 0;
}
