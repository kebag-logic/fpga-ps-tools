// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// fabric_model.h: a port (port.h) on a model of the fabric and of Linux's
// interrupt. The mailbox is the layer's own model, mbx_model.c.
//
// The state lies in shared memory: it outlives a program that is killed, as
// the fabric and the kernel do. Time is the model's own, so every run is the
// same. It moves only while a program waits or sleeps, or as a test says.

#ifndef FABRIC_MODEL_H
#define FABRIC_MODEL_H

#include <stdbool.h>
#include <stdint.h>

#include "mbx_model.h"
#include "port.h"

#ifdef __cplusplus
extern "C" {
#endif

enum call { CALL_LOAD, CALL_STORE, CALL_ARM, CALL_WAIT, CALL_WOKEN, CALL_SLEEP };

struct trace_entry {
	enum call call;
	enum block block;
	uint32_t offset, value;
	uint32_t at_ms;
	bool line;		// the level after the call
};

#define TRACE_ENTRIES 65536u

struct fabric_model {
	struct mbx_model *box;	// own_box, or the one that a test of the layer brings
	struct mbx_model own_box;
	uint64_t linux_us;	// Linux's clock: the mailbox's NOW_MS starts again with each reset
	uint32_t csr_id, csr_version, rst_epoch;
	uint32_t chi[0x200 / 4];

	// Linux's side of interrupt 61: uio_pdrv_genirq and uio
	bool masked;
	int32_t came;		// what a read of /dev/uio0 returns
	uint32_t lost;		// so many of the next interrupts never reach the program
	bool arm_fails, wait_fails;

	// The program's calls
	uint32_t calls;
	uint32_t kill_at;	// SIGKILL before this call, counted from 1; 0: never
	uint32_t trace_used;
	struct trace_entry trace[TRACE_ENTRIES];

	// Called for each millisecond, and before each call of the program
	void (*on_ms)(struct fabric_model *model);
	void (*on_call)(struct fabric_model *model);
};

// A fabric as the board of 2 January 2027 answered (README-FABRIC.md), with the
// directory of CHI_CONTRACT.md. In new shared memory.
struct fabric_model *fabric_model_new(void);
void fabric_model_free(struct fabric_model *model);

// The port on this model, as a program gets it that opens /dev/uio0 now.
const struct port *fabric_model_open(struct fabric_model *model);

bool fabric_model_line(const struct fabric_model *model);
void fabric_model_advance(struct fabric_model *model, uint32_t ms);
void fabric_model_advance_us(struct fabric_model *model, uint64_t us);
// What a reset of the datapath does: the mailbox with its clock, its rings and
// its enables, and the CHI registers of the host start again; RST_EPOCH moves.
void fabric_model_reset_datapath(struct fabric_model *model);
// Linux looks at the line: call it after a change that no call of the program made.
void fabric_model_interrupt(struct fabric_model *model);

#ifdef __cplusplus
}
#endif

#endif
