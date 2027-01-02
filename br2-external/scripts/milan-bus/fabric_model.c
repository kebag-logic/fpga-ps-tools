// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// fabric_model.c: see fabric_model.h.

#include "fabric_model.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

// CHI_CONTRACT.md, written out: a wrong constant in the back end must not hide here
enum { CHI_IRQ_STATUS = 0x20, CHI_IRQ_ENABLE = 0x24, RST_EPOCH = 0x720 };

static struct fabric_model *open_model;
static int32_t seen;		// by this program: uio keeps it for each open file

struct fabric_model *fabric_model_new(void)
{
	static const uint32_t directory[4][3] = {
		{ 0x80FF0001, 0x000000, 0x10000 },	// CSR
		{ 0x80FF0002, 0x100000, 0x8000 },	// MBX
		{ 0x00000003, 0x110000, 0x1000 },	// MOVER, not in an image for the ARM
		{ 0x80FF0004, 0x120000, 0x1000 },	// CHI
	};
	struct fabric_model *m = mmap(NULL, sizeof(*m), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);

	if (m == MAP_FAILED)
		abort();
	m->box = &m->own_box;
	mbx_model_reset(m->box);
	m->csr_id = 0x4D494C4E;
	m->csr_version = 0x00030060;
	m->rst_epoch = 1;
	m->chi[0x00 / 4] = 0x43480200;
	m->chi[0x04 / 4] = 0x00006411;
	m->chi[0x18 / 4] = 4;
	for (unsigned i = 0; i < 4; i++)
		for (unsigned word = 0; word < 3; word++)
			m->chi[(0x100 + i * 0x10) / 4 + word] = directory[i][word];
	return m;
}

void fabric_model_free(struct fabric_model *m)
{
	munmap(m, sizeof(*m));
}

bool fabric_model_line(const struct fabric_model *m)
{
	return mbx_model_irq(m->box) && m->chi[CHI_IRQ_ENABLE / 4] & 1;
}

void fabric_model_interrupt(struct fabric_model *m)
{
	if (m->masked || !fabric_model_line(m))
		return;
	m->masked = true;
	if (m->lost)
		m->lost--;
	else
		m->came++;
}

void fabric_model_advance(struct fabric_model *m, uint32_t ms)
{
	while (ms--) {
		mbx_model_advance_ms(m->box, 1);
		if (m->on_ms)
			m->on_ms(m);
		fabric_model_interrupt(m);
	}
}

static struct fabric_model *enter(void)
{
	if (++open_model->calls == open_model->kill_at)
		raise(SIGKILL);
	return open_model;
}

static void leave(struct fabric_model *m, enum call call, enum block block, uint32_t offset, uint32_t value)
{
	fabric_model_interrupt(m);
	if (m->trace_used < TRACE_ENTRIES)
		m->trace[m->trace_used++] = (struct trace_entry){
			call, block, offset, value, m->box->now_ms, fabric_model_line(m),
		};
}

static uint32_t model_load(enum block block, uint32_t offset)
{
	struct fabric_model *m = enter();
	uint32_t value = 0;

	if (block == BLOCK_MBX)
		value = mbx_model_read(m->box, offset);
	else if (block == BLOCK_CSR)
		value = offset == 0 ? m->csr_id : offset == 4 ? m->csr_version : offset == RST_EPOCH ? m->rst_epoch : 0;
	else if (offset == CHI_IRQ_STATUS)
		value = mbx_model_irq(m->box);
	else if (offset < sizeof(m->chi))
		value = m->chi[offset / 4];
	leave(m, CALL_LOAD, block, offset, value);
	return value;
}

static void model_store(enum block block, uint32_t offset, uint32_t value)
{
	struct fabric_model *m = enter();

	if (block == BLOCK_MBX)
		mbx_model_write(m->box, offset, value, 0xF);
	else if (block == BLOCK_CHI && offset < sizeof(m->chi))
		m->chi[offset / 4] = value;
	leave(m, CALL_STORE, block, offset, value);
}

static bool model_arm(void)
{
	struct fabric_model *m = enter();

	m->masked = false;
	leave(m, CALL_ARM, BLOCK_CHI, 0, 1);
	return !m->broken;
}

static enum irq_wait model_wait_irq(unsigned most_ms)
{
	struct fabric_model *m = enter();
	enum irq_wait end = IRQ_TIMEOUT;

	leave(m, CALL_WAIT, BLOCK_CHI, 0, most_ms);
	for (unsigned ms = 0; m->came == seen && ms < most_ms; ms++)
		fabric_model_advance(m, 1);
	if (m->came != seen)
		end = IRQ_CAME;
	seen = m->came;
	leave(m, CALL_WOKEN, BLOCK_CHI, 0, end);
	return end;
}

const struct port *fabric_model_open(struct fabric_model *m)
{
	static const struct port port = { model_load, model_store, model_arm, model_wait_irq };

	open_model = m;
	seen = m->came;
	return &port;
}
