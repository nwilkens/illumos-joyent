/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 *
 * A full copy of the text of the CDDL should have accompanied this
 * source.  A copy of the CDDL is also available via the Internet at
 * http://www.illumos.org/license/CDDL.
 */

/*
 * Copyright 2026 Edgecast Cloud LLC.
 */

#include "payload_common.h"

	.text
	.globl	start
start:
	movz	x1, #(MEM_LOC_DATA >> 32), lsl #32
	movk	x1, #(MEM_LOC_DATA & 0xffff)
	ldr	x0, [x1]
	hvc	#0
1:	b	1b
