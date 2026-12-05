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
 * LX brand arm64-specific routines.
 *
 * Entering Linux code (lx_runexe()) and handing system calls to the usermode
 * emulation library (lx_emulate_user()) fail.  Both need the brand data that
 * lx keeps in a ucontext_t, and the arm64 ucontext_t has no room for it.
 */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/klwp.h>
#include <sys/brand.h>
#include <sys/controlregs.h>
#include <sys/lx_brand.h>
#include <sys/lx_misc.h>

/*
 * Linux on arm64 has no PTRACE_GETREGS, PTRACE_GETFPREGS, PTRACE_GETFPXREGS,
 * PTRACE_PEEKUSER or their set counterparts.  The arm64 kernel returns EIO
 * for them; tracers use PTRACE_GETREGSET instead.
 */

/* ARGSUSED */
int
lx_user_regs_copyin(lx_lwp_data_t *lwpd, void *uregsp)
{
	return (EIO);
}

/* ARGSUSED */
int
lx_user_regs_copyout(lx_lwp_data_t *lwpd, void *uregsp)
{
	return (EIO);
}

/* ARGSUSED */
int
lx_user_fpregs_copyin(lx_lwp_data_t *lwpd, void *uregsp)
{
	return (EIO);
}

/* ARGSUSED */
int
lx_user_fpregs_copyout(lx_lwp_data_t *lwpd, void *uregsp)
{
	return (EIO);
}

/* ARGSUSED */
int
lx_user_fpxregs_copyin(lx_lwp_data_t *lwpd, void *uregsp)
{
	return (EIO);
}

/* ARGSUSED */
int
lx_user_fpxregs_copyout(lx_lwp_data_t *lwpd, void *uregsp)
{
	return (EIO);
}

/* ARGSUSED */
int
lx_ptrace_peekuser(lx_lwp_data_t *lwpd, uintptr_t offset, void *uptr)
{
	return (EIO);
}

/* ARGSUSED */
int
lx_ptrace_pokeuser(lx_lwp_data_t *lwpd, uintptr_t offset, void *uptr)
{
	return (EIO);
}

/* ARGSUSED */
int
lx_runexe(klwp_t *lwp, void *ucp)
{
	return (ENOTSUP);
}

/*
 * The thread pointer of a running LWP is live in tpidr_el0 and is saved to
 * pcb_tpidr only when it is switched out.
 */
ulong_t
lx_tpidr_get(klwp_t *lwp)
{
	if (lwp == ttolwp(curthread))
		return (read_tpidr_el0());
	return (lwp->lwp_pcb.pcb_tpidr);
}

void
lx_tpidr_set(klwp_t *lwp, ulong_t tp)
{
	if (lwp == ttolwp(curthread))
		write_tpidr_el0(tp);
	else
		lwp->lwp_pcb.pcb_tpidr = tp;
}

/*
 * Load the native thread pointer before returning to native code.  Linux code
 * sets tpidr_el0 without a system call, so the caller must already have saved
 * the Linux value in br_lx_tpidr.
 */
void
lx_switch_to_native(klwp_t *lwp)
{
	lx_lwp_data_t *lwpd = lwptolxlwp(lwp);

	if (lwpd->br_ntv_tpidr != 0)
		lx_tpidr_set(lwp, lwpd->br_ntv_tpidr);
}

/* ARGSUSED */
void
lx_emulate_user(klwp_t *lwp, int syscall_num, uintptr_t *args)
{
	exit(CLD_KILLED, SIGSYS);
}
