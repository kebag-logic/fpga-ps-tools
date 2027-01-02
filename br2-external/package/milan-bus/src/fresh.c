// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// fresh.c: start on a mailbox that another run has used.
//
// A program that was killed leaves timers armed and records in the rings. The
// protocols number their timers from 1 at each start, so an old TIMER record
// could pass for a new one.
//
// The publications and the face block are left alone: the datapath plays from
// them, and the streams go on while the control program starts again.

#include "fresh.h"

#include "mbx.h"

#define MOST_EVENTS (MBX_EVT_WORDS / MBX_EV_WORDS)

bool fresh_mailbox(struct old_records *old)
{
	static const uint32_t rx_words[MBX_N_CH] = MBX_CH_RX_WORDS_TBL;
	struct mbx_event event;
	struct mbx_frame frame;
	struct old_records taken = { 0 };

	if (!mbx_open())
		return false;
	mbx_irq_enable(0);
	mbx_filter_open(0);
	mbx_tick_enable(false);
	for (unsigned slot = 0; slot < MBX_N_TIMERS; slot++)
		mbx_timer_cancel(slot);

	// The timers and the tick post nothing more, so their last record is
	// within one ring of here. What follows it is news and may stay.
	for (unsigned i = 0; i < MOST_EVENTS && mbx_event_take(&event); i++)
		taken.events++;
	for (unsigned ch = 0; ch < MBX_N_CH; ch++)
		for (unsigned i = 0; i < rx_words[ch] / MBX_RX_HDR_WORDS; i++) {
			if (mbx_rx_take(ch, &frame) == MBX_STATUS_EMPTY)
				break;
			taken.frames++;
		}
	if (old)
		*old = taken;
	return true;
}
