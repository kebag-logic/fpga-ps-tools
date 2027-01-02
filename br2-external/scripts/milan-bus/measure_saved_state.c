// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// measure_saved_state.c: how long the worker of saved_state.c takes for a save, on
// the file system that FILE lies on. Without the store and its pace of a step each
// 10 ms. It is no test: a time says something only about the disk it ran on.
//
// usage: measure_saved_state FILE CONTAINER-BYTES SAVES
// FILE must not exist; it is removed at the end.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "saved_state.h"

#define ADDRESS 0u
#define SLOT (5u * 65536u)

static const struct nvm_flash *port;

static int compare(const void *a, const void *b)
{
	const double x = *(const double *)a, y = *(const double *)b;

	return (x > y) - (x < y);
}

static void wait_for(int refused)
{
	const struct timespec moment = { 0, 20000 };
	int busy = refused ? -1 : 1;

	while (busy == 1) {
		nanosleep(&moment, NULL);
		busy = port->busy(NULL);
	}
	if (busy) {
		fprintf(stderr, "a write failed\n");
		exit(1);
	}
}

static void print(const char *what, double *ms, int count)
{
	qsort(ms, (size_t)count, sizeof(*ms), compare);
	printf("%s, ms: median %.2f, 99 %% below %.2f, longest %.2f\n", what, ms[count / 2], ms[count * 99 / 100], ms[count - 1]);
}

int main(int count, char **text)
{
	if (count != 4 || !access(text[1], F_OK)) {
		fprintf(stderr, "usage: measure_saved_state NEW-FILE CONTAINER-BYTES SAVES\n");
		return 64;
	}
	const uint32_t bytes = (uint32_t)atoi(text[2]);
	const int saves = atoi(text[3]);
	const struct saved_state_layout layout = { ADDRESS, 2u * SLOT, SLOT, bytes, 256u, 65536u };
	double *const last = calloc((size_t)saves, sizeof(double)), *const whole = calloc((size_t)saves, sizeof(double));
	uint8_t page[256];
	const char *why = saved_state_open(text[1], &layout, &port);

	if (why || !last || !whole || saves < 1 || bytes < 1 || bytes > SLOT) {
		fprintf(stderr, "%s\n", why ? why : "wrong numbers");
		return 1;
	}
	for (int i = 0; i < saves; i++) {
		const uint32_t slot = ADDRESS + (i % 2 ? SLOT : 0);
		const uint64_t began = port->now_us(NULL);
		uint64_t last_began = began;

		wait_for(port->erase(NULL, slot));
		memset(page, i, sizeof(page));
		for (uint32_t at = 0; at < bytes; at += 256u) {
			last_began = port->now_us(NULL);
			wait_for(port->program(NULL, slot + at, page, bytes - at < 256u ? bytes - at : 256u));
		}
		last[i] = (double)(port->now_us(NULL) - last_began) / 1000.0;
		whole[i] = (double)(port->now_us(NULL) - began) / 1000.0;
	}
	printf("%d saves of %u bytes\n", saves, (unsigned)bytes);
	print("last page until it is on the disk", last, saves);
	print("all writes of the save and its sync", whole, saves);
	saved_state_close();
	unlink(text[1]);
	return 0;
}
