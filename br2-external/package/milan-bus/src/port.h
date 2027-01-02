// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// port.h: the seam to the hardware, and where the window's blocks lie.
//
// uio.c is the real port. The tests put a model of the fabric and of Linux's
// interrupt in its place.

#ifndef PORT_H
#define PORT_H

#include <stdbool.h>
#include <stdint.h>

enum block { BLOCK_CSR, BLOCK_MBX, BLOCK_CHI, BLOCKS };

struct block_place {
	const char *name;	// as the device tree names the map
	uint32_t address;	// on the bus
	uint32_t bytes;
};
extern const struct block_place block_places[BLOCKS];

enum irq_wait {
	IRQ_CAME,
	IRQ_TIMEOUT,
	IRQ_SIGNAL,		// a signal ended the wait early
	IRQ_BROKEN,		// the device does not answer any more
};

struct port {
	// One aligned 32-bit access each, in program order
	uint32_t (*load)(enum block block, uint32_t offset);
	void (*store)(enum block block, uint32_t offset, uint32_t value);
	// Linux masks the interrupt each time it comes; only this unmasks it
	bool (*arm)(void);
	enum irq_wait (*wait_irq)(unsigned most_ms);
	// Linux's own clock, which no reset of the fabric touches
	uint64_t (*clock_us)(void);
	void (*sleep_us)(unsigned us);	// a signal may end it early
};

#endif
