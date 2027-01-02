// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// layer_seam.c: stands in for host/mbx_plat_host.c, so that the layer's own
// tests reach their model through the back end: mbx_hal.h in bus.c, then this
// port, then mbx_model.c.

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#include "bus.h"
#include "fabric_model.h"
#include "mbx_hal.h"
#include "report.h"

static struct fabric_model *fabric;
static const struct port *model;
static void (*test_wait)(void *ctx);
static void *test_wait_ctx;
static mbx_host_trace_fn trace_fn;
static void *trace_ctx;

static uint32_t traced_load(enum block block, uint32_t offset)
{
	uint32_t value = model->load(block, offset);

	if (trace_fn && block == BLOCK_MBX)
		trace_fn(trace_ctx, false, offset, value);
	return value;
}

static void traced_store(enum block block, uint32_t offset, uint32_t value)
{
	if (trace_fn && block == BLOCK_MBX)
		trace_fn(trace_ctx, true, offset, value);
	model->store(block, offset, value);
}

// The layer's tests bring a wait of their own, which moves the model's time.
static void tests_sleep(unsigned us)
{
	(void)us;
	if (test_wait)
		test_wait(test_wait_ctx);
	fabric_model_interrupt(fabric);
}

static enum irq_wait tests_wait(unsigned most_ms)
{
	tests_sleep(most_ms);
	return model->wait_irq(0);
}

// The layer's tests know nothing of bus_pass (bus.h).
void __real_mbx_hal_wait(void);
void __wrap_mbx_hal_wait(void)
{
	if (bus_pass() != BUS_GO)
		stop("RST_EPOCH has moved in a test that does not move it");
	__real_mbx_hal_wait();
}

void mbx_model_bind(struct mbx_model *box, void (*wait)(void *ctx), void *ctx)
{
	static struct port port;
	const struct image_identity image = { .none = true };

	if (!fabric) {
		fabric = fabric_model_new();
		model = fabric_model_open(fabric);
		port = (struct port){ traced_load, traced_store, model->arm, tests_wait, model->clock_us, tests_sleep };
	}
	fabric->box = box;
	test_wait = wait;
	test_wait_ctx = ctx;
	const char *why = bus_attach(&port, &image);
	if (why)
		stop("%s", why);
}

void mbx_host_trace(mbx_host_trace_fn fn, void *ctx)
{
	trace_fn = fn;
	trace_ctx = ctx;
}

// report.c without the start-up log, which the many binds would repeat
void report(const char *format, ...)
{
	(void)format;
}

const char *refusal(const char *format, ...)
{
	static char text[200];
	va_list list;

	va_start(list, format);
	vsnprintf(text, sizeof(text), format, list);
	va_end(list);
	return text;
}

void stop(const char *format, ...)
{
	va_list list;

	va_start(list, format);
	fputs("STOP: ", stderr);
	vfprintf(stderr, format, list);
	fputc('\n', stderr);
	va_end(list);
	exit(1);
}
