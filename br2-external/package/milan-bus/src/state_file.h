// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// state_file.h: the file that holds the saved state: one page that says what it
// is, then the store's journal, byte for byte.

#ifndef STATE_FILE_H
#define STATE_FILE_H

#include <stdbool.h>
#include <stdint.h>

#define STATE_FILE_HEAD_BYTES 4096u
// What a read past Linux's memory asks of place, buffer and size.
#define STATE_FILE_ALIGN 4096u

struct state_file {
	int writes;
	int reads;	// past Linux's memory, from the disk
};

// Opens the file, or makes a new, empty one where there is none, and fills
// `journal` with what the disk holds, which may be less than Linux's memory
// does. `journal` is aligned to STATE_FILE_ALIGN and at least as long as the
// head; `address` is its place in the store's address space.
// NULL, or the refusal. Takes as long as the disk does.
const char *state_file_open(const char *path, uint32_t address, uint8_t *journal, uint32_t bytes,
			    struct state_file *file);
void state_file_close(const struct state_file *file);

// `place` counts from the journal's first byte. False: errno has the reason.
bool state_file_write(const struct state_file *file, uint32_t place, const uint8_t *from, uint32_t bytes);
bool state_file_sync(const struct state_file *file);
bool state_file_read(const struct state_file *file, uint32_t place, uint8_t *to, uint32_t bytes);

#endif
