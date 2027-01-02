// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// priorities.h: what the real-time programs on the ARM may take, in one table.
//
// The order follows the traffic's: the streams are the fabric's own, then gPTP
// and SRP, then ATDECC and MAAP, then everything else.
//
//   above 60  the gPTP program    reserved, no value used yet
//   60        the control loop    SRP, ATDECC, MAAP
//   50        interrupt threads   the kernel's own value, in the real-time profile only
//   none      everything else

#ifndef PRIORITIES_H
#define PRIORITIES_H

#define PRIORITY_CONTROL_LOOP 60

// A thread at 60 that never sleeps keeps everything below it off its CPU. So the
// loop sleeps REST_US
//   - when a wait would return at once for a record that the loop does not take;
//   - after BUSY_MOST_US awake, each sleep of its own counted against that.
// Others get one REST_US for each BUSY_MOST_US and the pass that runs over it:
// 1/16 of the CPU with short passes, and the 5 % that Linux would take by itself
// as long as no pass is longer than 2 ms. Linux takes them in one piece of 50 ms.
// What it costs a service step of the loop: milan-bus.c has the calculation.
#define REST_US 500u
#define BUSY_MOST_US 7500u

#endif
