// SPDX-License-Identifier: GPL-2.0+
/*
 * U-Boot builds with -Werror=strict-prototypes, and Vivado exports functions
 * declared as "int ps7_init()". Silence that one diagnostic here, so the
 * exported file stays exactly as it is in the XSA.
 */
#pragma GCC diagnostic ignored "-Wstrict-prototypes"
#include "ps7_init_gpl.c"
