// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// realtime.c: a fixed real-time priority and locked memory (CHI-L06).

#include "realtime.h"

#include <errno.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

#include "report.h"

static long locked_kib(void)
{
	FILE *status = fopen("/proc/self/status", "r");
	char line[128];
	long kib = 0;

	while (status && fgets(line, sizeof(line), status))
		if (sscanf(line, "VmLck: %ld kB", &kib) == 1)
			break;
	if (status)
		fclose(status);
	return kib;
}

const char *realtime_start(int priority)
{
	struct sched_param param = { .sched_priority = priority };
	struct timespec step;

	if (clock_getres(CLOCK_MONOTONIC, &step) || step.tv_sec || step.tv_nsec > 1000000)
		return refusal("the kernel's timers are coarser than 1 ms: is CONFIG_HIGH_RES_TIMERS on?");
	if (mlockall(MCL_CURRENT | MCL_FUTURE))
		return refusal("the memory cannot be locked: %s", strerror(errno));
	if (sched_setscheduler(0, SCHED_FIFO, &param))
		return refusal("no real-time priority %d: %s", priority, strerror(errno));

	memset(&param, 0, sizeof(param));
	long kib = locked_kib();
	if (sched_getscheduler(0) != SCHED_FIFO || sched_getparam(0, &param) || param.sched_priority != priority)
		return refusal("the kernel did not keep SCHED_FIFO %d", priority);
	if (kib <= 0)
		return refusal("the kernel says that no memory is locked");
	report("real time: SCHED_FIFO priority %d, %ld KiB of memory locked", param.sched_priority, kib);
	return NULL;
}
