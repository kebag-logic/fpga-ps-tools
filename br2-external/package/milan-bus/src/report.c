// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// report.c: what the program says.

#include "report.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

static void line(FILE *to, const char *word, const char *format, va_list list)
{
	fputs(word, to);
	vfprintf(to, format, list);
	fputc('\n', to);
	fflush(to);
	if (isatty(fileno(to)))
		tcdrain(fileno(to));
}

void report(const char *format, ...)
{
	va_list list;

	va_start(list, format);
	line(stdout, "", format, list);
	va_end(list);
}

void report_aside(const char *format, ...)
{
	char text[300];
	va_list list;

	va_start(list, format);
	int used = vsnprintf(text, sizeof(text) - 1, format, list);
	va_end(list);
	if (used < 0)
		return;
	if ((size_t)used > sizeof(text) - 2)
		used = sizeof(text) - 2;
	text[used++] = '\n';
	if (write(STDOUT_FILENO, text, (size_t)used) < 0)
		return;		// nobody is left to tell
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
	line(stderr, "STOP: ", format, list);
	va_end(list);
	exit(1);
}
