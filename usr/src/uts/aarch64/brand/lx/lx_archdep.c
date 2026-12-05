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
#include <sys/archsystm.h>
#include <sys/controlregs.h>
#include <sys/privregs.h>
#include <sys/stack.h>
#include <sys/ucontext.h>
#include <sys/watchpoint.h>
#include <sys/sdt.h>
#include <sys/uio.h>
#include <sys/sysmacros.h>
#include <sys/lx_brand.h>
#include <sys/lx_misc.h>

/* SPSR M[4:0], 0 for AArch64 EL0t. */
#define	LX_PSR_MODE_MASK	0x1f
#define	LX_PSR_NZCV		(PSR_N | PSR_Z | PSR_C | PSR_V)

/*
 * Linux on arm64 has no PTRACE_GETREGS, PTRACE_GETFPREGS, PTRACE_GETFPXREGS,
 * PTRACE_PEEKUSER or their set counterparts.  The arm64 kernel returns EIO
 * for them; tracers use PTRACE_GETREGSET instead.
 */

int
lx_user_regs_copyin(lx_lwp_data_t *lwpd __unused, void *uregsp __unused)
{
	return (EIO);
}

int
lx_user_regs_copyout(lx_lwp_data_t *lwpd __unused, void *uregsp __unused)
{
	return (EIO);
}

int
lx_user_fpregs_copyin(lx_lwp_data_t *lwpd __unused, void *uregsp __unused)
{
	return (EIO);
}

int
lx_user_fpregs_copyout(lx_lwp_data_t *lwpd __unused, void *uregsp __unused)
{
	return (EIO);
}

int
lx_user_fpxregs_copyin(lx_lwp_data_t *lwpd __unused, void *uregsp __unused)
{
	return (EIO);
}

int
lx_user_fpxregs_copyout(lx_lwp_data_t *lwpd __unused, void *uregsp __unused)
{
	return (EIO);
}

int
lx_ptrace_peekuser(lx_lwp_data_t *lwpd __unused, uintptr_t offset __unused,
    void *uptr __unused)
{
	return (EIO);
}

int
lx_ptrace_pokeuser(lx_lwp_data_t *lwpd __unused, uintptr_t offset __unused,
    void *uptr __unused)
{
	return (EIO);
}

/*
 * Register sets for PTRACE_GETREGSET and PTRACE_SETREGSET, from the Linux
 * headers include/uapi/linux/elf.h and arch/arm64/include/uapi/asm/ptrace.h.
 */
#define	LX_NT_PRSTATUS		1
#define	LX_NT_PRFPREG		2
#define	LX_NT_ARM_TLS		0x401

typedef struct lx_user_pt_regs {
	uint64_t	lxur_regs[31];
	uint64_t	lxur_sp;
	uint64_t	lxur_pc;
	uint64_t	lxur_pstate;
} lx_user_pt_regs_t;

typedef struct lx_user_fpsimd_state {
	upad128_t	lxuf_vregs[32];
	uint32_t	lxuf_fpsr;
	uint32_t	lxuf_fpcr;
	uint32_t	lxuf_reserved[2];
} lx_user_fpsimd_state_t;

typedef union lx_user_regset {
	lx_user_pt_regs_t	lxrs_gpr;
	lx_user_fpsimd_state_t	lxrs_fpr;
	uint64_t		lxrs_tls[2];
} lx_user_regset_t;

CTASSERT(sizeof (lx_user_pt_regs_t) == 272);
CTASSERT(sizeof (lx_user_fpsimd_state_t) == 528);
CTASSERT(sizeof (lx_user_regset_t) == 528);
CTASSERT(REG_X0 == 0);

static int
lx_rw_uc(proc_t *p, void *ucp, void *kucp, size_t ucsz, boolean_t writing)
{
	int error = 0;
	size_t rem = ucsz;
	off_t pos = 0;

	VERIFY(MUTEX_HELD(&p->p_lock));

	/*
	 * Grab P_PR_LOCK so that we can drop p_lock while doing I/O.
	 */
	sprlock_proc(p);

	/*
	 * Drop p_lock while we do I/O to avoid deadlock with the clock thread.
	 */
	mutex_exit(&p->p_lock);
	while (rem != 0) {
		uintptr_t addr = (uintptr_t)ucp + pos;
		size_t len = MIN(rem, PAGESIZE - (addr & PAGEOFFSET));

		if (writing) {
			error = uwrite(p, (caddr_t)kucp + pos, len, addr);
		} else {
			error = uread(p, (caddr_t)kucp + pos, len, addr);
		}

		if (error != 0) {
			break;
		}

		rem -= len;
		pos += len;
	}
	mutex_enter(&p->p_lock);

	sprunlock(p);
	mutex_enter(&p->p_lock);

	return (error);
}

/*
 * The Linux thread pointer is live in the LWP only while it runs Linux code.
 */
static ulong_t
lx_regset_tp_get(lx_lwp_data_t *lwpd)
{
	if (lwpd->br_stack_mode == LX_STACK_MODE_BRAND)
		return (lx_tpidr_get(lwpd->br_lwp));
	return (lwpd->br_lx_tpidr);
}

static void
lx_regset_tp_set(lx_lwp_data_t *lwpd, ulong_t tp)
{
	if (lwpd->br_stack_mode == LX_STACK_MODE_BRAND)
		lx_tpidr_set(lwpd->br_lwp, tp);
	else
		lwpd->br_lx_tpidr = tp;
}

/*
 * A stopped LWP saves tpidr_el0 and its FP registers to the pcb as it
 * switches off its CPU, which can still be under way when the stop is seen.
 * The switch releases t_lock when it is done.
 */
static void
lx_regset_wait_offcpu(lx_lwp_data_t *lwpd)
{
	kthread_t *t = lwptot(lwpd->br_lwp);

	if (t == curthread)
		return;
	kpreempt_disable();
	while (!lock_try(&t->t_lock))
		SMT_PAUSE();
	lock_clear(&t->t_lock);
	kpreempt_enable();
}

/*
 * Read or write the Linux register state where lx_regs_location() finds it,
 * with forwrite when it is to be written so both use the same location.
 */
static int
lx_regset_uc(lx_lwp_data_t *lwpd, ucontext_t *uc, boolean_t forwrite,
    boolean_t writing)
{
	klwp_t *lwp = lwpd->br_lwp;
	void *ucp;

	switch (lx_regs_location(lwpd, &ucp, forwrite)) {
	case LX_REG_LOC_LWP:
		if (writing) {
			setgregs(lwp, uc->uc_mcontext.gregs);
			setfpregs(lwp, &uc->uc_mcontext.fpregs);
		} else {
			getgregs(lwp, uc->uc_mcontext.gregs);
			getfpregs(lwp, &uc->uc_mcontext.fpregs);
		}
		return (0);

	case LX_REG_LOC_UCP:
		if (lx_rw_uc(lwptoproc(lwp), ucp, uc, sizeof (*uc),
		    writing) != 0) {
			return (EIO);
		}
		if (!writing && (uc->uc_flags & UC_FPU) == 0) {
			bzero(&uc->uc_mcontext.fpregs,
			    sizeof (uc->uc_mcontext.fpregs));
		}
		return (0);

	default:
		return (EIO);
	}
}

/*
 * As on Linux, x7 reads as 0 at a system call entry stop and 1 at an exit
 * stop, and a tracer's change to it there is discarded.
 */
static boolean_t
lx_regset_syscall_stop(lx_lwp_data_t *lwpd)
{
	return (lwpd->br_ptrace_whatstop == LX_PR_SYSENTRY ||
	    lwpd->br_ptrace_whatstop == LX_PR_SYSEXIT);
}

static int
lx_regset_get(lx_lwp_data_t *lwpd, int type, lx_user_regset_t *rs,
    boolean_t forwrite)
{
	ucontext_t uc;
	uint_t i;

	if (type == LX_NT_ARM_TLS) {
		rs->lxrs_tls[0] = lx_regset_tp_get(lwpd);
		return (0);
	}

	bzero(&uc, sizeof (uc));
	if (lx_regset_uc(lwpd, &uc, forwrite, B_FALSE) != 0)
		return (EIO);

	switch (type) {
	case LX_NT_PRSTATUS:
		for (i = 0; i < ARRAY_SIZE(rs->lxrs_gpr.lxur_regs); i++)
			rs->lxrs_gpr.lxur_regs[i] = uc.uc_mcontext.gregs[i];
		rs->lxrs_gpr.lxur_sp = uc.uc_mcontext.gregs[REG_SP];
		rs->lxrs_gpr.lxur_pc = uc.uc_mcontext.gregs[REG_PC];
		rs->lxrs_gpr.lxur_pstate = uc.uc_mcontext.gregs[REG_SPSR];
		if (!forwrite && lx_regset_syscall_stop(lwpd)) {
			rs->lxrs_gpr.lxur_regs[7] =
			    lwpd->br_ptrace_whatstop == LX_PR_SYSENTRY ? 0 : 1;
		}
		return (0);

	case LX_NT_PRFPREG:
		bcopy(uc.uc_mcontext.fpregs.d_fpregs, rs->lxrs_fpr.lxuf_vregs,
		    sizeof (rs->lxrs_fpr.lxuf_vregs));
		rs->lxrs_fpr.lxuf_fpsr = uc.uc_mcontext.fpregs.fp_sr;
		rs->lxrs_fpr.lxuf_fpcr = uc.uc_mcontext.fpregs.fp_cr;
		return (0);

	default:
		return (EINVAL);
	}
}

static int
lx_regset_set(lx_lwp_data_t *lwpd, int type, lx_user_regset_t *rs)
{
	ucontext_t uc;
	uint64_t pstate, x7;
	uint_t i;

	if (type == LX_NT_ARM_TLS) {
		lx_regset_tp_set(lwpd, rs->lxrs_tls[0]);
		return (0);
	}

	/*
	 * Read first so that everything the set does not cover, including
	 * the thread pointer, is written back unchanged.
	 */
	bzero(&uc, sizeof (uc));
	if (lx_regset_uc(lwpd, &uc, B_TRUE, B_FALSE) != 0)
		return (EIO);

	switch (type) {
	case LX_NT_PRSTATUS:
		/*
		 * As Linux valid_user_regs(), refuse anything but EL0t with
		 * the interrupt masks clear.  Only the condition flags change.
		 */
		pstate = rs->lxrs_gpr.lxur_pstate;
		if ((pstate & (LX_PSR_MODE_MASK | PSR_D | PSR_A | PSR_I |
		    PSR_F)) != 0) {
			return (EINVAL);
		}
		x7 = uc.uc_mcontext.gregs[REG_X7];
		for (i = 0; i < ARRAY_SIZE(rs->lxrs_gpr.lxur_regs); i++)
			uc.uc_mcontext.gregs[i] = rs->lxrs_gpr.lxur_regs[i];
		if (lx_regset_syscall_stop(lwpd))
			uc.uc_mcontext.gregs[REG_X7] = x7;
		uc.uc_mcontext.gregs[REG_SP] = rs->lxrs_gpr.lxur_sp;
		uc.uc_mcontext.gregs[REG_PC] = rs->lxrs_gpr.lxur_pc;
		uc.uc_mcontext.gregs[REG_SPSR] =
		    (uc.uc_mcontext.gregs[REG_SPSR] & ~LX_PSR_NZCV) |
		    (pstate & LX_PSR_NZCV);
		break;

	case LX_NT_PRFPREG:
		bcopy(rs->lxrs_fpr.lxuf_vregs, uc.uc_mcontext.fpregs.d_fpregs,
		    sizeof (uc.uc_mcontext.fpregs.d_fpregs));
		uc.uc_mcontext.fpregs.fp_sr =
		    rs->lxrs_fpr.lxuf_fpsr & FPSR_USER_MASK;
		uc.uc_mcontext.fpregs.fp_cr =
		    rs->lxrs_fpr.lxuf_fpcr & FPCR_USER_MASK;
		uc.uc_flags |= UC_FPU;
		break;

	default:
		return (EINVAL);
	}

	if (lx_regset_uc(lwpd, &uc, B_TRUE, B_TRUE) != 0)
		return (EIO);
	return (0);
}

/*
 * PTRACE_GETREGSET and PTRACE_SETREGSET.  As in Linux, the length must be a
 * multiple of the register size, is cut down to the size of the set, and is
 * written back to the caller's iovec.
 */
int
lx_user_regset(lx_lwp_data_t *lwpd, int type, void *uiovp, boolean_t set)
{
	struct iovec *uiov = uiovp;
	struct iovec iov;
	lx_user_regset_t rs;
	size_t unit, max;
	int error;

	switch (type) {
	case LX_NT_PRSTATUS:
		unit = sizeof (uint64_t);
		max = sizeof (lx_user_pt_regs_t);
		break;
	case LX_NT_PRFPREG:
		unit = sizeof (uint32_t);
		max = sizeof (lx_user_fpsimd_state_t);
		break;
	case LX_NT_ARM_TLS:
		unit = sizeof (uint64_t);
		max = sizeof (rs.lxrs_tls);
		break;
	default:
		return (EINVAL);
	}

	if (copyin(uiov, &iov, sizeof (iov)) != 0)
		return (EFAULT);
	if (iov.iov_len % unit != 0)
		return (EINVAL);
	iov.iov_len = MIN(iov.iov_len, max);

	lx_regset_wait_offcpu(lwpd);

	bzero(&rs, sizeof (rs));
	if ((error = lx_regset_get(lwpd, type, &rs, set)) != 0)
		return (error);

	if (set) {
		if (copyin(iov.iov_base, &rs, iov.iov_len) != 0)
			return (EFAULT);
		if ((error = lx_regset_set(lwpd, type, &rs)) != 0)
			return (error);
	} else {
		if (copyout(&rs, iov.iov_base, iov.iov_len) != 0)
			return (EFAULT);
	}

	if (suword64(&uiov->iov_len, (uint64_t)iov.iov_len) != 0)
		return (EFAULT);

	return (0);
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
	if (top < frsz || top > (uintptr_t)p->p_as->a_userlimit) {
		watched = 0;
		sp = top;
		goto badstack;
	}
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
