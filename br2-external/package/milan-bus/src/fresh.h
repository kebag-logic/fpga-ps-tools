// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// fresh.h: start on a mailbox that another run has used.

#ifndef FRESH_H
#define FRESH_H

#include <stdbool.h>

// Every source of the mailbox off, and nothing of an earlier run left in its
// receive and event rings. Before ctrl_loop_open, after each bus_attach.
// False if the mailbox has another contract. Counts what it took out of the
// rings in old, unless that is NULL. Timers that were armed cannot be counted:
// no register tells.
struct old_records {
	unsigned events, frames;
};
bool fresh_mailbox(struct old_records *old);

#endif
