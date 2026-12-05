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
 * Copyright 2006 Sun Microsystems, Inc.  All rights reserved.
 * Use is subject to license terms.
 * Copyright 2014 Joyent, Inc.  All rights reserved.
 * Copyright 2026 Edgecast Cloud LLC.
 */

#include <sys/asm_linkage.h>

	/*
	 * C language startup routine for the lx brand shared library.  It
	 * calls lx_init(int argc, char *argv[], char *envp[]), which does not
	 * return.  The stack at entry is laid out as described in
	 * usr/src/cmd/sgs/rtld/aarch64/boot.S, with sp pointing at argc.
	 */
	ENTRY_NP(_start)
	stp	xzr, xzr, [sp, #-16]!
	mov	x29, sp

	ldr	x0, [sp, #16]
	add	x1, sp, #24
	add	x2, x1, x0, lsl #3
	add	x2, x2, #8
	bl	lx_init
	brk	#0
	SET_SIZE(_start)
