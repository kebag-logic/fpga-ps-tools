// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// identity.h: is this the fabric that the program was made for?

#ifndef IDENTITY_H
#define IDENTITY_H

#include "port.h"

// What the image must answer in CHI_BUILD. An image without an identity
// answers 0 and is accepted only if the operator said so.
struct image_identity {
	bool none;
	uint64_t value;		// when not none; never 0
};

// Read the identity words in the contract's order (CHI_CONTRACT.md, "How a
// host attaches"). NULL, or the refusal that names the word. With in_the_log
// each is named before its read: an access to a fabric that is not there hangs
// the ARM, and then the last line tells which it was.
const char *identity_check(const struct port *port, const struct image_identity *wanted, bool in_the_log);

#endif
