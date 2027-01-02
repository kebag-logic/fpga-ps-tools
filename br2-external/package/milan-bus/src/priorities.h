// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// priorities.h: the one table of real-time priorities on the ARM.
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

#endif
