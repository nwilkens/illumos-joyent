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

#ifndef _SYS_LX_SIGSTACK_H
#define	_SYS_LX_SIGSTACK_H

#if !defined(_ASM)
#include <sys/lx_types.h>
#include <sys/ucontext.h>
#include <sys/lx_signal.h>
#include <lx_signum.h>

#endif	/* !defined(_ASM) */

#ifdef	__cplusplus
extern "C" {
#endif

/*
 * Two flavors of Linux signal stacks:
 *
 * lx_sigstack - used for "modern" signal handlers, in practice those
 *               that have the sigaction(2) flag SA_SIGINFO set
 *
 * lx_oldsigstack - used for legacy signal handlers, those that do not have
 *		    the sigaction(2) flag SA_SIGINFO set or that were setup via
 *		    the signal(2) call.
 *
 * NOTE: Since these structures will be placed on the stack and stack math will
 *	 be done with their sizes, for the 32-bit code they must be word
 *	 aligned in size (4 bytes) so the stack remains word aligned per the
 *	 i386 ABI, or, for 64-bit code they must be 16 byte aligned as per the
 *	 AMD64 ABI.
 *
 *	 The precise layout of these stack frames is also potentially
 *	 depended on by particularly esoteric (or broken) software, and
 *	 should be preserved.  The Linux structures (rt_sigframe, et al)
 *	 are defined in "arch/x86/include/asm/sigframe.h".
 */
#if defined(__aarch64__)
/*
 * This is the Linux struct rt_sigframe followed by the frame record that
 * x29 points to when the handler is called.
 */
typedef struct lx_sigstack {
	lx_siginfo_t si;
	lx_ucontext_t uc;
	uint64_t fr_fp;
	uint64_t fr_lr;
} lx_sigstack_t;

/* Register arguments for the handler: x0, x1, x2, x29, x30 */
#define	LX_SIG_NHARGS		5

extern void lx_sigframe_init(uintptr_t);
extern void lx_build_signal_frame(int, siginfo_t *, void *, void *,
    uintptr_t *);
#elif defined(_LP64)
typedef struct lx_sigstack {
	void (*retaddr)();	/* address of real lx_rt_sigreturn code */
	lx_ucontext_t uc;	/* saved user context */
	lx_siginfo_t si;	/* saved signal information */
	lx_fpstate_t fpstate;	/* saved FP state */
	char pad[2];		/* stack alignment */
} lx_sigstack_t;
#else
struct lx_sigstack {
	void (*retaddr)();	/* address of real lx_rt_sigreturn code */
	int sig;		/* signal number */
	lx_siginfo_t *sip;	/* points to "si" if valid, NULL if not */
	lx_ucontext_t *ucp;	/* points to "uc" */
	lx_siginfo_t si;	/* saved signal information */
	lx_ucontext_t uc;	/* saved user context */
	lx_fpstate_t fpstate;	/* saved FP state */
	char trampoline[8];	/* code for trampoline to lx_rt_sigreturn() */
};
#endif

#if !defined(LX_SIG_NHARGS)
#define	LX_SIG_NHARGS		3
#endif

#ifdef	__cplusplus
}
#endif

#endif	/* _SYS_LX_SIGSTACK_H */
