// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// uio.h: the fabric's window and its interrupt through /dev/uio0.

#ifndef UIO_H
#define UIO_H

#include "port.h"

// Check that /dev/uio0 is the window of a loaded fabric, map it, and hold it
// against a second program. No access to the fabric. NULL and *port, or the
// refusal. UIO_NO_WINDOW alone means that this start has no fabric.
const char *uio_open(const struct port **port);

extern const char UIO_NO_WINDOW[];

#endif
