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

/*
 * Run by bhyve with a virtio device at 0:1:0, whose BAR 0 is an I/O BAR.
 * vCPU 0 writes BAR_A to BAR 0 in a loop while vCPU 1, in a loop, turns
 * decoding off, writes BAR_B and turns decoding on.  Then vCPU 0 places the
 * BAR at BAR_C and at BAR_A, and each time checks that the virtio status
 * register answers there, and only while decoding is on; bhyve reads all-ones
 * where nothing is mapped.  If all is well the guest writes pass_msg to the
 * UART and powers off; on a failure it resets, with the code in CTL_FAIL.
 */
#include "payload_common.h"
#include "payload_smp.h"

#define	ECFG_DEV	0xe0008000	/* bus 0, device 1, function 0 */
#define	CFG_CMD		0x04
#define	CFG_BAR0	0x10
#define	CMD_DECODE	0x7		/* I/O, memory, bus master */
#define	BAR_A		0xdf800000
#define	BAR_B		0xdf810000
#define	BAR_C		0xdf820000
#define	VT_STATUS	0x12		/* legacy virtio device status */
#define	ITERS		100000
#define	PSCI_SYSTEM_RESET_FN	0x84000009
#define	UART_DR		0x10000

/* Fail with \code unless x0 is \val. */
	.macro	want val, code
	mov	x14, #\val
	cmp	x0, x14
	b.eq	95f
	mov	x1, #\code
	b	fail
95:
	.endm

/* Place BAR 0 at \addr. */
	.macro	place addr
	ldimm	x1, \addr
	str	w1, [x21, #CFG_BAR0]
	.endm

/* x0 = the status register read back after writing 1 to it at \addr. */
	.macro	probe addr
	ldimm	x1, (\addr + VT_STATUS)
	mov	w0, #1
	strb	w0, [x1]
	ldrb	w0, [x1]
	strb	wzr, [x1]
	.endm

	.text
	.globl	start
start:
	ldimm	x20, SMP_CTL
	ldimm	x21, ECFG_DEV
	ldr	w0, [x21, #CFG_BAR0]
	and	x0, x0, #1
	want	1, 1

	mov	w1, #CMD_DECODE
	str	w1, [x21, #CFG_CMD]
	ldimm	x0, PSCI_CPU_ON_FN
	mov	x1, #1
	adr	x2, secondary
	mov	x3, #0
	hvc	#0
	want	0, 2

	ldimm	x1, BAR_A
	ldimm	x19, ITERS
1:	str	w1, [x21, #CFG_BAR0]
	subs	x19, x19, #1
	b.ne	1b

	smp_deadline x22, 120
2:	ldr	x0, [x20, #(CTL_PHASE * 8)]
	cbnz	x0, 3f
	smp_expired x22, timeout
	b	2b
3:
	mov	w1, #CMD_DECODE
	str	w1, [x21, #CFG_CMD]
	place	BAR_C
	probe	BAR_C
	want	1, 3
	probe	BAR_A
	want	0xff, 4
	probe	BAR_B
	want	0xff, 5
	str	wzr, [x21, #CFG_CMD]
	probe	BAR_C
	want	0xff, 9
	mov	w1, #CMD_DECODE
	str	w1, [x21, #CFG_CMD]
	place	BAR_A
	probe	BAR_A
	want	1, 6
	probe	BAR_C
	want	0xff, 7

	ldimm	x1, UART_DR
	adr	x2, pass_msg
4:	ldrb	w0, [x2], #1
	cbz	w0, 5f
	str	w0, [x1]
	b	4b
5:	ldimm	x0, PSCI_SYSTEM_OFF_FN
	hvc	#0
	b	.

timeout:
	mov	x1, #8
fail:
	str	x1, [x20, #(CTL_FAIL * 8)]
	ldimm	x0, PSCI_SYSTEM_RESET_FN
	hvc	#0
	b	.

secondary:
	ldimm	x20, SMP_CTL
	ldimm	x21, ECFG_DEV
	ldimm	x1, BAR_B
	mov	w2, #CMD_DECODE
	ldimm	x19, ITERS
1:	str	wzr, [x21, #CFG_CMD]
	str	w1, [x21, #CFG_BAR0]
	str	w2, [x21, #CFG_CMD]
	subs	x19, x19, #1
	b.ne	1b
	mov	x0, #1
	str	x0, [x20, #(CTL_PHASE * 8)]
	ldimm	x0, PSCI_CPU_OFF_FN
	hvc	#0
	b	.

pass_msg:
	.asciz	"bar_relocate: guest checks passed\n"

	.balign	8
	.ltorg
