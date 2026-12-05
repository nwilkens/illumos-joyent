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

#include <sys/asm_linkage.h>
#include <sys/lx_syscalls.h>

/*
 * The time functions make the Linux system call; there is no comm page on
 * arm64 to read the time from.  Unwinders and debuggers recognise the
 * signal return trampoline by its two instructions, which must not change.
 * The nop before it is there for unwinders that look up the return address
 * minus one, as in Linux.
 */

	.text
	.align	4
	nop
	ALTENTRY(__kernel_rt_sigreturn)
	mov	x8, #LX_SYS_rt_sigreturn
	svc	#0
	SET_SIZE(__kernel_rt_sigreturn)

	ENTRY_NP(__kernel_gettimeofday)
	mov	x8, #LX_SYS_gettimeofday
	svc	#0
	ret
	SET_SIZE(__kernel_gettimeofday)

	ENTRY_NP(__kernel_clock_gettime)
	mov	x8, #LX_SYS_clock_gettime
	svc	#0
	ret
	SET_SIZE(__kernel_clock_gettime)

	ENTRY_NP(__kernel_clock_getres)
	mov	x8, #LX_SYS_clock_getres
	svc	#0
	ret
	SET_SIZE(__kernel_clock_getres)
