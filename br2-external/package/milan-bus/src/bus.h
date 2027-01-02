// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// bus.h: the layer's bus ports on the fabric's window, and their life.
//
// bus.c implements mbx_hal.h and ctrl_plat_io.h. Those five calls cannot report
// an error, so a wrong use of them ends the program before the access:
// before bus_attach, after RST_EPOCH has moved, or outside the blocks.

#ifndef BUS_H
#define BUS_H

#include "identity.h"
#include "port.h"

// The longest sleep of mbx_hal_wait (CHI-L07). Longer than the mailbox's tick,
// 10 ms, so that a healthy run never ends one this way; short enough to stay,
// with a pass, inside the loop's service step of 20 ms (CTRL_LOOP_T_SVC_MS).
#define BUS_WAIT_MOST_MS 12u

// Check the fabric and take it: at the start, and again after BUS_ATTACH_AGAIN.
// NULL, or the refusal. The mailbox is then as the last host left it.
const char *bus_attach(const struct port *port, const struct image_identity *wanted);

enum bus_state {
	BUS_GO,
	BUS_ATTACH_AGAIN,	// the datapath was reset: nothing set in it before counts any more
};

// Call once before each service pass. Writes CHI_HOST_ALIVE (CHI-L05).
enum bus_state bus_pass(void);

// Give the fabric back: its interrupt line goes low and stays low.
void bus_detach(void);

struct bus_counts {
	uint32_t passes;
	uint32_t interrupts;	// waits that an interrupt ended
	uint32_t timeouts;	// waits that only the bound ended
};
struct bus_counts bus_counts(void);

#endif
