// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// realtime.h: a fixed real-time priority and locked memory (CHI-L06).

#ifndef REALTIME_H
#define REALTIME_H

// For the calling thread alone. Reports what the kernel then says it has.
// NULL, or the refusal.
const char *realtime_start(int priority);

#endif
