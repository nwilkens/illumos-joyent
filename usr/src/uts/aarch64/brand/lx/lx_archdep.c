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
 */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/klwp.h>
#include <sys/brand.h>
#include <sys/controlregs.h>
#include <sys/privregs.h>
#include <sys/stack.h>
#include <sys/ucontext.h>
#include <sys/watchpoint.h>
#include <sys/sdt.h>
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

extern int getsetcontext(int, void *);

/*
 * Load registers and repoint the stack and program counter.  This function is
 * used by the B_JUMP_TO_LINUX brand system call to revector to a Linux
 * entrypoint.  lx_restorecontext() sets the stack mode and the Linux thread
 * pointer from the flags in the context.
 */
int
lx_runexe(klwp_t *lwp, void *ucp)
{
	lx_lwp_data_t *lwpd = lwptolxlwp(lwp);

	VERIFY(lwpd->br_stack_mode == LX_STACK_MODE_NATIVE ||
	    lwpd->br_stack_mode == LX_STACK_MODE_INIT);

	/*
	 * Preserve the thread pointer set and used by native illumos code.
	 */
	lwpd->br_ntv_tpidr = lx_tpidr_get(lwp);

	return (getsetcontext(SETCONTEXT, ucp));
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

/*
 * Call frame for the usermode emulation handler:
 *    lx_emulate(ucontext_t *ucp, int syscall_num, uintptr_t *args)
 *
 * old sp: --------------------------------------------------------------
 *  |      - ucontext_t              (register state for emulation)
 *  V      - uintptr_t[6]            (system call arguments array)
 * new sp: --------------------------------------------------------------
 *
 * The arguments are passed in x0, x1 and x2.  The handler never returns, so
 * the link register and frame pointer are zero.
 */
void
lx_emulate_user(klwp_t *lwp, int syscall_num, uintptr_t *args)
{
	lx_lwp_data_t *lwpd = lwptolxlwp(lwp);
	struct regs *rp = lwptoregs(lwp);
	label_t lab;
	uintptr_t uc_addr;
	uintptr_t args_addr;
	uintptr_t top;
	/*
	 * Variables used after on_fault() returns for a fault
	 * must be volatile.
	 */
	volatile size_t frsz;
	volatile uintptr_t sp;
	volatile proc_t *p = lwptoproc(lwp);
	volatile int watched;

	/*
	 * We should not be able to get here unless we are running Linux
	 * code for a system call we cannot emulate in the kernel.
	 */
	VERIFY(lwpd->br_stack_mode == LX_STACK_MODE_BRAND);

	frsz = SA(sizeof (ucontext_t)) + SA(6 * sizeof (uintptr_t));
	VERIFY((frsz & (STACK_ALIGN - 1UL)) == 0);

	if (lwpd->br_ntv_stack == lwpd->br_ntv_stack_current) {
		/*
		 * Nobody else is using the stack right now, so start at the
		 * top.
		 */
		top = lwpd->br_ntv_stack_current;
	} else {
		top = lwpd->br_ntv_stack_current - STACK_RESERVE;
	}
	top = top & ~(STACK_ALIGN - 1);
	sp = top - frsz;

	uc_addr = top - SA(sizeof (ucontext_t));
	args_addr = uc_addr - SA(6 * sizeof (uintptr_t));

	watched = watch_disable_addr((caddr_t)sp, frsz, S_WRITE);

	/*
	 * Save the register state we preserved on the way into this brand
	 * system call and drop it on the native stack.
	 */
	{
		ucontext_t uc;

		/*
		 * We do not want to save the signal mask for an emulation
		 * context.  Some emulated system calls alter the signal mask;
		 * restoring it when the emulation is complete would clobber
		 * those intentional side effects.
		 */
		savecontext(&uc, NULL);

		if (on_fault(&lab)) {
			goto badstack;
		}

		/*
		 * Mark this as a system call emulation context:
		 */
		uc.uc_brand_data[0] = (void *)((uintptr_t)
		    uc.uc_brand_data[0] | LX_UC_FRAME_IS_SYSCALL);

		copyout_noerr(&uc, (void *)(uintptr_t)uc_addr, sizeof (uc));
	}

	DTRACE_PROBE3(oldcontext__set, klwp_t *, lwp,
	    uintptr_t, lwp->lwp_oldcontext, uintptr_t, uc_addr);
	lwp->lwp_oldcontext = (uintptr_t)uc_addr;

	/*
	 * Copy the system call arguments out to userland:
	 */
	copyout_noerr(args, (void *)(uintptr_t)args_addr,
	    6 * sizeof (uintptr_t));

	no_fault();
	if (watched) {
		watch_enable_addr((caddr_t)sp, frsz, S_WRITE);
	}

	/*
	 * Pass the arguments to lx_emulate() in the appropriate registers.
	 */
	rp->r_x0 = uc_addr;
	rp->r_x1 = syscall_num;
	rp->r_x2 = args_addr;

	/*
	 * We set every register the handler sees, so post_syscall() must
	 * leave them alone.
	 */
	lwp->lwp_eosys = JUSTRETURN;
	curthread->t_post_sys = 1;
	aston(curthread);

	/*
	 * Save the Linux thread pointer before native code replaces it.
	 */
	lwpd->br_lx_tpidr = lx_tpidr_get(lwp);

	/*
	 * Set stack pointer and return address to the usermode emulation
	 * handler:
	 */
	lwpd->br_stack_mode = LX_STACK_MODE_NATIVE;
	lx_lwp_set_native_stack_current(lwpd, sp);

	/*
	 * Divert execution, on our return, to the usermode emulation stack
	 * and handler:
	 */
	rp->r_x29 = 0;
	rp->r_x30 = 0;
	rp->r_sp = sp;
	rp->r_pc = ptolxproc(p)->l_handler;

	lx_switch_to_native(lwp);

	return;

badstack:
	no_fault();
	if (watched) {
		watch_enable_addr((caddr_t)sp, frsz, S_WRITE);
	}

#ifdef DEBUG
	printf("lx_emulate_user: bad native stack cmd=%s, pid=%d, sp=0x%lx\n",
	    PTOU(p)->u_comm, p->p_pid, sp);
#endif

	exit(CLD_KILLED, SIGSEGV);
}
