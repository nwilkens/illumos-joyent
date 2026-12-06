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
 * Run by bhyve as its bootrom.  The host pads the image to a size it chooses
 * and stores that size at rom_size.  bhyve must start the guest with x0 at the
 * first 1 MiB boundary at or past the end of the bootrom, and the device tree
 * must be there.  If so, the guest writes pass_msg to the UART and powers off;
 * otherwise it resets.
 */
#include "payload_common.h"
#include "payload_smp.h"

#define	FDT_ALIGN		0x100000
#define	FDT_MAGIC_LE		0xedfe0dd0	/* 0xd00dfeed, big-endian */
#define	PSCI_SYSTEM_RESET_FN	0x84000009
#define	UART_DR			0x10000

	.text
	.globl	start
start:
	mov	x19, x0
	adr	x1, rom_size
	ldr	x1, [x1]
	ldimm	x2, (FDT_ALIGN - 1)
	add	x1, x1, x2
	bic	x1, x1, x2
	ldimm	x2, MEM_LOC_RAM
	add	x1, x1, x2
	cmp	x19, x1
	b.ne	fail
	ldr	w0, [x19]
	ldimm	x1, FDT_MAGIC_LE
	cmp	w0, w1
	b.ne	fail

	ldimm	x1, UART_DR
	adr	x2, pass_msg
1:	ldrb	w0, [x2], #1
	cbz	w0, 2f
	str	w0, [x1]
	b	1b
2:	ldimm	x0, PSCI_SYSTEM_OFF_FN
	hvc	#0
	b	.

fail:
	ldimm	x0, PSCI_SYSTEM_RESET_FN
	hvc	#0
	b	.

pass_msg:
	.asciz	"bootrom_fdt: guest checks passed\n"

	/* The host finds rom_size by this marker. */
	.balign	8
	.ascii	"ROMSIZE:"
rom_size:
	.quad	0

	.balign	8
	.ltorg
