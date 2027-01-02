// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// bus.h: the layer's bus ports on the fabric's window, and their life.
//
// bus.c implements mbx_hal.h and ctrl_plat_io.h. Those five calls cannot report
// an error, so a wrong use of them ends the program before the access:
// before bus_attach, after RST_EPOCH has moved, or outside the blocks.
// They and the calls here belong to one thread: nothing here is locked.

#ifndef BUS_H
#define BUS_H

#include "identity.h"
#include "port.h"

// The longest sleep of mbx_hal_wait (CHI-L07). Longer than the mailbox's tick,
// 10 ms, so that a healthy run never ends one this way; short enough to stay,
// with a pass, inside the loop's service step of 20 ms (CTRL_LOOP_T_SVC_MS).
#define BUS_WAIT_MOST_MS 12u

// Check the fabric and take it, with each step in the log. NULL, or the refusal.
// The mailbox is then as the last host left it, and its interrupt is off until
// the first bus_pass: open the mailbox in between.
const char *bus_attach(const struct port *port, const struct image_identity *wanted);

enum bus_state {
	BUS_GO,
	BUS_ATTACH_AGAIN,	// the datapath was reset: nothing set in it before counts any more
};
enum bus_state bus_state(void);

// The same after BUS_ATTACH_AGAIN, with the same port and identity. Open the
// mailbox anew behind it: the reset has cleared it, and nothing here checks that
// you did. It writes no
// log: the window has answered before, and a slow console would hold up
// CHI_HOST_ALIVE, which the next bus_pass writes again.
const char *bus_attach_again(void);

// One call before EACH service pass. It carries what no call of the layer does:
// CHI_HOST_ALIVE (CHI-L05), the look at RST_EPOCH, and the rest of a busy loop
// (priorities.h). So the layer's ctrl_loop_run, which knows nothing of it, must
// not be used here. A second mbx_hal_wait without it ends the program.
enum bus_state bus_pass(void);

// Give the fabric back: its interrupt line goes low and stays low.
void bus_detach(void);

// Tallies since the start of the program
struct bus_counts {
	uint32_t attaches;
	uint32_t passes;
	uint32_t interrupts;	// waits that an interrupt ended
	uint32_t timeouts;	// waits that only the bound ended
	uint32_t held_rests;	// sleeps because the line was held for a record that was not taken
	uint32_t busy_rests;	// sleeps because the loop had no end of work
};
struct bus_counts bus_counts(void);

#endif
