// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// milan-bus.c: the control loop as a Linux program, without a protocol yet.
//
// It attaches to the fabric and runs the layer's own loop, which counts the
// mailbox's centiseconds. The control firmware takes the place of that counter;
// only then is there a state to save, and saved_state.c gets its caller.

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bus.h"
#include "ctrl_loop.h"
#include "fresh.h"
#include "mbx.h"
#include "mbx_hal.h"
#include "priorities.h"
#include "realtime.h"
#include "report.h"
#include "uio.h"

// The loop owes an answer within its service step of 20 ms, CTRL_LOOP_T_SVC_MS,
// which it reaches in ten passes. What our sleeps take from that:
//
// Busy: a rest is due after each 7.5 ms awake, so a step has three at most, 1.5 ms.
// Ten passes of 1.85 ms and the rests are 20 ms. Ten passes that use the whole
// share the layer gives them, 2 ms, are 21.5 ms: accepted while no protocol runs.
#define RESTS_IN_A_STEP (1u + 1000u * CTRL_LOOP_T_SVC_MS / BUSY_MOST_US)
#define STEP_US(pass_us) (CTRL_LOOP_SHARE_PASSES * (pass_us) + RESTS_IN_A_STEP * REST_US)
_Static_assert(STEP_US(1850u) <= 1000u * CTRL_LOOP_T_SVC_MS, "passes of 1.85 ms break the service step");
_Static_assert(STEP_US(CTRL_LOOP_SHARE_US) <= 21500u, "whole passes take more than the 21.5 ms that are accepted");
// An interrupt was lost: 12 ms asleep, then 7.5 ms of passes before a rest is due.
_Static_assert(1000u * BUS_WAIT_MOST_MS + BUSY_MOST_US <= 1000u * CTRL_LOOP_T_SVC_MS,
	       "a rest falls into the service step behind a lost interrupt");
// Others get the 5 % at which Linux would step in, with whole passes, too.
_Static_assert(20u * REST_US >= REST_US + BUSY_MOST_US + CTRL_LOOP_SHARE_US, "Linux would stop the loop for 50 ms");

static const char USAGE[] =
	"usage: milan-bus (--image IDENTITY | --image-without-identity) [--seconds N]\n"
	"  --image IDENTITY            run only on the image whose CHI_BUILD is these 16 hex digits\n"
	"  --image-without-identity    run on an image whose CHI_BUILD is 0\n"
	"  --seconds N                 end after N seconds; otherwise at a signal\n"
	"exit code: 0 GOOD, 1 STOP, 2 NO WINDOW, 64 wrong options\n";

struct options {
	struct image_identity image;
	uint32_t seconds;	// 0: no end
};

static volatile sig_atomic_t told_to_end;
static uint32_t centiseconds;

static void on_signal(int number)
{
	(void)number;
	told_to_end = 1;
}

// Every signal that would end the program lets it give the fabric back first.
// Not the faults: the program cannot go on behind them. Nor the two numbers
// that the C library keeps for itself. After those, as after SIGKILL, the next
// start finds the mailbox in use and clears it.
static void catch_signals(void)
{
	static const int others[] = {
		SIGKILL, SIGSTOP, SIGTTIN, SIGTTOU, SIGCONT, SIGCHLD, SIGURG, SIGWINCH,
		SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT, SIGSYS,
	};
	const struct sigaction end = { .sa_handler = on_signal };

	for (int number = 1; number <= SIGRTMAX; number++) {
		bool other = false;

		for (unsigned i = 0; i < sizeof(others) / sizeof(others[0]); i++)
			other |= number == others[i];
		if (!other)
			sigaction(number, &end, NULL);
	}
	// Started with & on the console: waiting for its output (report.c) would stop the program
	signal(SIGTTOU, SIG_IGN);
}

static void on_centisecond(void)
{
	centiseconds++;
}

static bool parse_image(const char *text, struct image_identity *image)
{
	if (strlen(text) != 16 || strspn(text, "0123456789abcdefABCDEF") != 16)
		return false;
	image->value = strtoull(text, NULL, 16);
	return image->value != 0;
}

static bool parse_seconds(const char *text, uint32_t *seconds)
{
	char *end;
	unsigned long value;

	errno = 0;
	value = strtoul(text, &end, 10);
	*seconds = (uint32_t)value;
	return !errno && *text >= '0' && *text <= '9' && !*end && value >= 1 && value <= 1000000;
}

static bool parse(int count, char **text, struct options *options)
{
	*options = (struct options){ 0 };
	for (int i = 1; i < count; i++) {
		const char *value = i + 1 < count ? text[i + 1] : "";

		if (!strcmp(text[i], "--image-without-identity"))
			options->image.none = true;
		else if (!strcmp(text[i], "--image") && parse_image(value, &options->image))
			i++;
		else if (!strcmp(text[i], "--seconds") && parse_seconds(value, &options->seconds))
			i++;
		else
			return false;
	}
	return options->image.none != (options->image.value != 0);
}

// Behind an attach: a mailbox without a past, and the loop on it.
//
// A reset of the datapath sets everything in the fabric back, its clock too.
// What we keep over it, and why:
//   options, priority, /dev/uio0       not the fabric's
//   Linux's count and mask of 61       one wait may return early, which is always right
//   told_to_end, rest.c's times        Linux's, as are the two times in main and run
//   centiseconds, bus_counts           tallies of the whole run
//   mbx.c's count of sent frames       orders frames that wait together; none waits after a reset
// Everything else is set anew here, in bus_attach_again or in mbx_open.
//
// Returns Linux's time right before the tick goes on.
static uint64_t open_loop(const struct port *port, const char *why_not_attached, struct ctrl_loop *loop,
			  struct old_records *old)
{
	static const uint64_t no_mac[MBX_N_IF];	// no channel is open, so no frame is compared with it

	if (why_not_attached)
		stop("%s", why_not_attached);
	ctrl_loop_init(loop);
	if (!fresh_mailbox(old))
		stop("the mailbox has another contract: ID 0x%08" PRIx32 ", CAPS 0x%08" PRIx32,
		     mbx_hal_read32(MBX_REG_ID), mbx_hal_read32(MBX_REG_CAPS));
	if (!ctrl_loop_add_tick(loop, on_centisecond))
		stop("the control loop takes no tick");
	const uint64_t tick_on = port->clock_us();
	if (!ctrl_loop_open(loop, 0, no_mac))
		stop("the control loop does not open");
	return tick_on;
}

// Until a signal or the end of the time, which begins here: a slow console before it takes nothing from it.
static void run(const struct port *port, uint32_t seconds, struct ctrl_loop *loop)
{
	const uint64_t began = port->clock_us();
	uint32_t reported = bus_counts().attaches;

	while (!told_to_end && (!seconds || port->clock_us() - began < seconds * UINT64_C(1000000))) {
		if (bus_pass() == BUS_ATTACH_AGAIN) {
			open_loop(port, bus_attach_again(), loop, NULL);
			continue;
		}
		// Not before the pass: the console is slow, and CHI_HOST_ALIVE waits for nobody
		if (bus_counts().attaches != reported) {
			reported = bus_counts().attaches;
			report("RST_EPOCH has moved: the datapath was reset; attach %" PRIu32, reported);
		}
		ctrl_loop_step(loop);
	}
}

int main(int count, char **text)
{
	static struct ctrl_loop loop;
	const struct port *port;
	struct options options;
	struct old_records old;
	const char *why;

	if (!parse(count, text, &options)) {
		fputs(USAGE, stderr);
		return 64;
	}
	catch_signals();
	why = uio_open(&port);
	if (why == UIO_NO_WINDOW) {
		report("NO WINDOW: %s", why);
		return 2;
	}
	if (!why)
		why = realtime_start(PRIORITY_CONTROL_LOOP);
	if (why)
		stop("%s", why);
	// The last line compares the ticks with this time, so both begin together. Not behind the two lines
	// below: each waits for the serial port, 20 ms on the board, and the mailbox counts meanwhile.
	const uint64_t tick_on = open_loop(port, bus_attach(port, &options.image), &loop, &old);
	report("taken out of the mailbox: %u old event records, %u old frames", old.events, old.frames);
	report("the loop runs, longest wait %u ms", BUS_WAIT_MOST_MS);

	run(port, options.seconds, &loop);
	const uint64_t ran_ms = (port->clock_us() - tick_on) / 1000;

	if (bus_state() == BUS_GO)
		fresh_mailbox(NULL);
	bus_detach();
	const struct bus_counts counts = bus_counts();
	report("GOOD: %" PRIu32 " centiseconds in %" PRIu64 " ms, %" PRIu32 " attach(es), %" PRIu32 " passes, %" PRIu32
	       " interrupts, %" PRIu32 " time-outs, rests: %" PRIu32 " held, %" PRIu32 " busy",
	       centiseconds, ran_ms, counts.attaches, counts.passes, counts.interrupts, counts.timeouts,
	       counts.held_rests, counts.busy_rests);
	return 0;
}
