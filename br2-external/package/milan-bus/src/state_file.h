// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// state_file.h: the file that holds the saved state: one page that says what it
// is, then the store's journal, byte for byte.

#ifndef STATE_FILE_H
#define STATE_FILE_H

#include <stdbool.h>
#include <stdint.h>

#define STATE_FILE_HEAD_BYTES 4096u
// What a read past Linux's memory asks of the buffer and of the journal's size.
#define STATE_FILE_ALIGN 4096u

// Opens the file, or makes a new, empty one where there is none, and fills
// `journal` with what the disk holds, which may be less than Linux's memory
// does. `address` is the journal's place in the store's address space.
// NULL, or the refusal. Takes as long as the disk does.
const char *state_file_open(const char *path, uint32_t address, uint8_t *journal, uint32_t bytes, int *file);

// `at` counts from the journal's first byte. False: errno has the reason.
bool state_file_write(int file, uint32_t at, const uint8_t *from, uint32_t bytes);
bool state_file_sync(int file);

#endif
