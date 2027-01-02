// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// rest.c: the loop leaves time to the threads below it (priorities.h).

#include "rest.h"

#include "priorities.h"

static const struct port *hardware;
static uint64_t since_us;	// awake, or asleep, since then
static uint64_t owed_us;	// awake time that no sleep has paid for, two rests' worth at most

void rest_begin(const struct port *port)
{
	hardware = port;
	since_us = hardware->clock_us();
	owed_us = 0;
}

void rest_falls_asleep(void)
{
	uint64_t now = hardware->clock_us();

	// A program that was away for long owes no row of rests
	owed_us += now - since_us;
	if (owed_us > 2 * BUSY_MOST_US)
		owed_us = 2 * BUSY_MOST_US;
	since_us = now;
}

// A wait that returned at once pays nothing
void rest_wakes_up(void)
{
	uint64_t now = hardware->clock_us();
	uint64_t paid = (now - since_us) * (BUSY_MOST_US / REST_US);

	owed_us -= paid < owed_us ? paid : owed_us;
	since_us = now;
}

void rest_now(void)
{
	rest_falls_asleep();
	hardware->sleep_us(REST_US);
	rest_wakes_up();
}

bool rest_if_busy(void)
{
	rest_falls_asleep();
	if (owed_us < BUSY_MOST_US)
		return false;
	rest_now();
	return true;
}
