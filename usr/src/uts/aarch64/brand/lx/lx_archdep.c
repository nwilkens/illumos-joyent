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
 * Entering Linux code (lx_runexe()), handing system calls to the usermode
 * emulation library (lx_emulate_user()) and switching between the Linux and
 * native thread pointers are not implemented yet.  They fail rather than
 * pretend to work.
 */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/klwp.h>
#include <sys/brand.h>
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

void
lx_switch_to_native(klwp_t *lwp)
{
	lx_lwp_data_t *lwpd = lwptolxlwp(lwp);

	/*
	 * Only lx_runexe() records a native thread pointer to switch back to,
	 * and it cannot yet succeed.  Without one there is nothing to do.
	 */
	if (lwpd->br_ntv_tpidr != 0)
		exit(CLD_KILLED, SIGSYS);
}

/* ARGSUSED */
void
lx_emulate_user(klwp_t *lwp, int syscall_num, uintptr_t *args)
{
	exit(CLD_KILLED, SIGSYS);
}
