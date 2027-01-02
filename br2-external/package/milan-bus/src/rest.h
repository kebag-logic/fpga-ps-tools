// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// rest.h: the loop leaves time to the threads below it (priorities.h).

#ifndef REST_H
#define REST_H

#include "port.h"

// Awake from now on, with nothing owed.
void rest_begin(const struct port *port);

// Sleep REST_US if BUSY_MOST_US of being awake are owed. True if it slept.
bool rest_if_busy(void);

// Sleep REST_US.
void rest_now(void);

// Around a sleep of another kind: its time counts, too.
void rest_falls_asleep(void);
void rest_wakes_up(void);

#endif
