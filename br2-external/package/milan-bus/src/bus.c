// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// bus.c: the layer's bus ports on the fabric's window, and their life.

#include "bus.h"

#include <inttypes.h>
#include <stddef.h>

#include "chi_contract.h"
#include "ctrl_plat_io.h"
#include "mbx_contract.h"
#include "mbx_hal.h"
#include "mbx_wire.h"
#include "report.h"
#include "rest.h"

#define CSR_RST_EPOCH 0x720u	// REGISTER_MAP.md in milan-fpga; no C header of it has this register

static const struct port *hardware;
static struct image_identity image;
static enum { DETACHED, ATTACHED, DATAPATH_RESET } state;
static uint32_t epoch;
static uint32_t alive;
static bool interrupt_on;	// since this attach
static bool passed;		// bus_pass was called since the last wait
static bool served;		// a record was taken or sent since the last wait
static bool rests_counted;	// since the first pass: the log before it waits for a slow console
static struct bus_counts counts;

static void look_at_epoch(void)
{
	if (state == ATTACHED && hardware->load(BLOCK_CSR, CSR_RST_EPOCH) != epoch)
		state = DATAPATH_RESET;
}

static void need_attached(const char *what)
{
	if (state == DETACHED)
		stop("%s: the fabric is not attached", what);
	if (state == DATAPATH_RESET)
		stop("%s: RST_EPOCH has moved, attach again first", what);
}

static const char *attach(bool in_the_log)
{
	const char *why;

	state = DETACHED;
	why = identity_check(hardware, &image, in_the_log);
	if (why)
		return why;
	epoch = hardware->load(BLOCK_CSR, CSR_RST_EPOCH);
	alive = hardware->load(BLOCK_CHI, CHI_REG_HOST_ALIVE);
	hardware->store(BLOCK_CHI, CHI_REG_IRQ_ENABLE, 0);
	interrupt_on = passed = served = false;
	state = ATTACHED;
	counts.attaches++;
	return NULL;
}

const char *bus_attach(const struct port *port, const struct image_identity *wanted)
{
	const char *why;

	hardware = port;
	image = *wanted;
	rests_counted = false;
	why = attach(true);
	if (!why)
		report("attached, RST_EPOCH %" PRIu32, epoch);
	return why;
}

const char *bus_attach_again(void)
{
	if (state == DETACHED)
		stop("attach again: the fabric was never attached");
	return attach(false);
}

enum bus_state bus_state(void)
{
	look_at_epoch();
	return state == DATAPATH_RESET ? BUS_ATTACH_AGAIN : BUS_GO;
}

enum bus_state bus_pass(void)
{
	if (state == DETACHED)
		need_attached("service pass");
	if (!rests_counted)
		rest_begin(hardware);
	else if (rest_if_busy())
		counts.busy_rests++;
	rests_counted = true;
	if (bus_state() == BUS_ATTACH_AGAIN)
		return BUS_ATTACH_AGAIN;
	hardware->store(BLOCK_CHI, CHI_REG_HOST_ALIVE, ++alive);
	if (!interrupt_on)
		hardware->store(BLOCK_CHI, CHI_REG_IRQ_ENABLE, 1u << CHI_IRQ_ENABLE_MBX_LSB);
	interrupt_on = passed = true;
	counts.passes++;
	return BUS_GO;
}

void bus_detach(void)
{
	if (state != DETACHED)
		hardware->store(BLOCK_CHI, CHI_REG_IRQ_ENABLE, 0);
	state = DETACHED;
}

struct bus_counts bus_counts(void)
{
	return counts;
}

static void need_mailbox_word(const char *what, uint32_t offset)
{
	need_attached(what);
	if (offset % 4 || offset >= block_places[BLOCK_MBX].bytes)
		stop("%s 0x%" PRIx32 ": not a word of the mailbox", what, offset);
}

// Is it the tail of a ring that we read, or the head of one that we fill?
static bool moves_a_ring(uint32_t offset)
{
	uint32_t in_channel = (offset - MBX_CH_BASE) % MBX_CH_STRIDE;

	return offset == MBX_REG_EVT_TAIL ||
	       (offset >= MBX_CH_BASE && offset < MBX_CH_BASE + MBX_N_CH * MBX_CH_STRIDE &&
		(in_channel == MBX_CH_REG_RX_TAIL || in_channel == MBX_CH_REG_TX_HEAD));
}

uint32_t mbx_hal_read32(uint32_t byte_offset)
{
	need_mailbox_word("read of mailbox offset", byte_offset);
	return hardware->load(BLOCK_MBX, byte_offset);
}

void mbx_hal_write32(uint32_t byte_offset, uint32_t value)
{
	need_mailbox_word("write to mailbox offset", byte_offset);
	hardware->store(BLOCK_MBX, byte_offset, value);
	served |= moves_a_ring(byte_offset);
}

static void sleep_until_interrupt(void)
{
	enum irq_wait end;

	if (!hardware->arm())
		stop("the interrupt cannot be switched on");
	rest_falls_asleep();
	end = hardware->wait_irq(BUS_WAIT_MOST_MS);
	rest_wakes_up();
	if (end == IRQ_BROKEN)
		stop("the interrupt's device does not answer");
	counts.interrupts += end == IRQ_CAME;
	counts.timeouts += end == IRQ_TIMEOUT;
}

// What came since the caller last looked at the rings holds the line high, a
// level, so arming with work waiting wakes at once: none is lost. But a record
// that the caller has seen and does not take would wake it for ever.
// Only the mailbox's source is looked at, the only one enabled. Another one that
// nobody serves would be slowed by the rest of a busy loop alone.
void mbx_hal_wait(void)
{
	need_attached("wait");
	if (!passed)
		stop("wait: no bus_pass since the last wait");
	// The answer to this load shows, too, that the stores before it have
	// arrived. Otherwise the line could be high for records already served.
	const bool line = mbx_field(hardware->load(BLOCK_CHI, CHI_REG_IRQ_STATUS), CHI_IRQ_STATUS_MBX_LSB,
				    CHI_IRQ_STATUS_MBX_WIDTH);
	if (line && !served) {
		rest_now();
		counts.held_rests++;
	} else {
		sleep_until_interrupt();
	}
	passed = served = false;
	look_at_epoch();
}

// The block that holds the register, the mailbox excepted: it has its own port.
static enum block need_register(const char *what, uintptr_t address)
{
	need_attached(what);
	for (unsigned i = 0; i < BLOCKS; i++) {
		const struct block_place *place = &block_places[i];

		if (i != BLOCK_MBX && address % 4 == 0 && address >= place->address &&
		    address - place->address < place->bytes)
			return (enum block)i;
	}
	stop("%s 0x%" PRIxPTR ": not a CSR or CHI register", what, address);
}

uint32_t ctrl_plat_io_read32(uintptr_t address)
{
	enum block block = need_register("read of address", address);

	return hardware->load(block, (uint32_t)(address - block_places[block].address));
}

void ctrl_plat_io_write32(uintptr_t address, uint32_t value)
{
	enum block block = need_register("write to address", address);
	uint32_t offset = (uint32_t)(address - block_places[block].address);

	// A new load under a running system hangs the bus (ZYNQ_ARM_HOST.md, "Access and load")
	if (block == BLOCK_CHI && offset == CHI_REG_RELOAD)
		stop("write to CHI_RELOAD: no new load while the system runs");
	hardware->store(block, offset, value);
}
