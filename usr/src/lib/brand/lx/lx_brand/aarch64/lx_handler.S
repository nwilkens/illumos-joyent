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
 * Copyright 2007 Sun Microsystems, Inc.  All rights reserved.
 * Use is subject to license terms.
 * Copyright 2015 Joyent, Inc.
 * Copyright 2026 Edgecast Cloud LLC.
 */

#include <sys/asm_linkage.h>
#include <sys/lx_syscalls.h>

	/*
	 * Signal return trampoline for when the vDSO is not mapped.  It is
	 * the same two instructions as __kernel_rt_sigreturn in the vDSO,
	 * which debuggers and unwinders match to find a signal frame.  The nop
	 * before it is there for unwinders that look up the return address
	 * minus one, as in Linux.
	 */
	.text
	.align	4
	nop
	ALTENTRY(lx_rt_sigreturn_tramp)
	mov	x8, #LX_SYS_rt_sigreturn
	svc	#0
	SET_SIZE(lx_rt_sigreturn_tramp)
