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
#include "payload_vectors.h"

#define	CASE(n)		mov x18, n; adr x19, 1f

	.text
	.globl	start
start:
	adr	x0, vectors
	msr	vbar_el1, x0
	isb
	mov	x2, #MMIO_TEST_ADDR

	CASE(1)
1:	ldp	x0, x1, [x2]			/* no syndrome */
	CASE(2)
1:	str	x1, [x2], #8			/* writeback: no syndrome */
	mov	x2, #MMIO_TEST_ADDR
	add	x0, x2, #0x100
	mov	x18, 3
	mov	x19, x0
	blr	x0				/* fetch outside RAM */
	mov	x2, #(1 << 39)
	CASE(4)
1:	ldr	x0, [x2]			/* beyond the IPA space */
	mov	x18, 5
	mov	x19, x2
	blr	x2				/* fetch beyond the IPA space */

	/* Cache maintenance on MMIO completes without an exception. */
	mov	x2, #MMIO_TEST_ADDR
	mov	x18, 6
	dc	civac, x2
	dc	cvac, x2
	mov	x10, #1

	/* At EL0: an access without syndrome, then SVC back to EL1 at 3f. */
	adr	x28, 3f
	adr	x0, el0_code
	msr	elr_el1, x0
	mov	x0, #0x3c0			/* EL0t, DAIF masked */
	msr	spsr_el1, x0
	mov	x18, 7
	adr	x19, el0_code
	eret
3:
	hvc	#1
1:	b	1b

el0_code:
	ldp	x0, x1, [x2]
	mov	x18, 8
	adr	x19, 1f
1:	svc	#0
1:	b	1b
