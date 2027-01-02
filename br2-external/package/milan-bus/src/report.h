// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// report.h: what the program says.

#ifndef REPORT_H
#define REPORT_H

// One line of the start-up log. It has left the serial port on return, so
// after a hang the last line names the access that hung.
__attribute__((format(printf, 1, 2)))
void report(const char *format, ...);

// The text of a refusal, for a check to return. Valid until the next one.
__attribute__((format(printf, 1, 2)))
const char *refusal(const char *format, ...);

// "STOP: ..." and the end of the program, without an access to the fabric.
__attribute__((noreturn, format(printf, 1, 2)))
void stop(const char *format, ...);

#endif
