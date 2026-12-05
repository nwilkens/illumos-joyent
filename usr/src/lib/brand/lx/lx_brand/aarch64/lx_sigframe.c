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
 * Linux arm64 signal frames, laid out as in arch/arm64/kernel/signal.c below
 * the frame that lx_sigdeliver() in signal.c places on the Linux stack:
 *
 *	+------------------------------+  higher addresses
 *	| lx_sigdeliver_frame_t        |
 *	+------------------------------+
 *	| frame record {x29, x30}      |  <- x29 at handler entry
 *	+------------------------------+
 *	| lx_ucontext_t                |  <- x2
 *	+------------------------------+
 *	| lx_siginfo_t                 |  <- x1, sp at handler entry
 *	+------------------------------+
 */

#include <sys/types.h>
#include <sys/param.h>
#include <sys/debug.h>
#include <sys/elf.h>
#include <sys/stack.h>
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <sys/lx_types.h>
#include <sys/lx_brand.h>
#include <sys/lx_misc.h>
#include <sys/lx_debug.h>
#include <sys/lx_signal.h>
#include <sys/lx_sigstack.h>
#include <sys/lx_syscall.h>
#include <sys/lx_syscalls.h>
#include <sys/lx_thread.h>
#include <lx_provider_impl.h>
#include <assert.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ucontext.h>
#include <unistd.h>

CTASSERT(sizeof (lx_stack_t) == 24);
CTASSERT(sizeof (lx_sigset_t) == 8);
CTASSERT(sizeof (lx_siginfo_t) == 128);
CTASSERT(sizeof (lx_fpsimd_context_t) == 528);
CTASSERT(offsetof(lx_sigcontext_t, sc_sp) == 256);
CTASSERT(offsetof(lx_sigcontext_t, sc_reserved) == 288);
CTASSERT(offsetof(lx_ucontext_t, uc_sigmask) == 40);
CTASSERT(offsetof(lx_ucontext_t, uc_mcontext) == 176);
CTASSERT(offsetof(lx_sigstack_t, uc) == 128);
CTASSERT(offsetof(lx_sigstack_t, fr_fp) == 4688);
CTASSERT((sizeof (lx_sigstack_t) & (STACK_ALIGN - 1)) == 0);

#define	LX_PSR_NZCV		0xf0000000UL
#define	LX_PSR_MODE_MASK	0x0000000fUL
#define	LX_PSR_MODE32		0x00000010UL
#define	LX_PSR_DAIF		0x000003c0UL

/* mov x8, #139; svc #0 */
#define	LX_SIGTRAMP_INSN0	0xd2801168U
#define	LX_SIGTRAMP_INSN1	0xd4000001U

extern void lx_rt_sigreturn_tramp(void);

static uintptr_t lx_sigtramp = (uintptr_t)lx_rt_sigreturn_tramp;

/*
 * Use the vDSO's __kernel_rt_sigreturn as the default restorer, as Linux
 * does.  It is the vDSO entry point.
 */
void
lx_sigframe_init(uintptr_t vdso)
{
	Elf64_Ehdr ehdr;
	uint32_t insn[2];

	if (vdso == 0 || uucopy((void *)vdso, &ehdr, sizeof (ehdr)) != 0)
		return;

	if (bcmp(ehdr.e_ident, ELFMAG, SELFMAG) != 0 ||
	    ehdr.e_ident[EI_CLASS] != ELFCLASS64 ||
	    ehdr.e_machine != EM_AARCH64 || ehdr.e_entry == 0 ||
	    ehdr.e_entry > LX_VDSO_SIZE - sizeof (insn) ||
	    (ehdr.e_entry & 3) != 0) {
		return;
	}

	if (uucopy((void *)(vdso + ehdr.e_entry), insn, sizeof (insn)) != 0 ||
	    insn[0] != LX_SIGTRAMP_INSN0 || insn[1] != LX_SIGTRAMP_INSN1) {
		return;
	}

	lx_sigtramp = vdso + ehdr.e_entry;
}

static void
lx_sigframe_segv(void)
{
	(void) syscall(SYS_brand, B_EXIT_AS_SIG, SIGSEGV);
	abort();
}

void
lx_build_signal_frame(int lx_sig, siginfo_t *sip, void *p, void *sp,
    uintptr_t *hargs)
{
	ucontext_t *ucp = p;
	lx_sigstack_t *ssp = sp;
	lx_sigstack_t frame;
	lx_ucontext_t *luc = &frame.uc;
	lx_fpsimd_context_t fpsimd;
	struct lx_sigaction *lxsap = lx_get_sigaction(lx_sig);
	lx_tsd_t *lxtsd = lx_get_tsd();
	lx_stack_t *alt = &lxtsd->lxtsd_sigaltstack;
	uint_t i;

	assert(((uintptr_t)sp & (STACK_ALIGN - 1)) == 0);
	bzero(&frame, sizeof (frame));

	if (sip != NULL)
		(void) stol_siginfo(sip, &frame.si);

	luc->uc_flags = 0;
	luc->uc_link = NULL;
	luc->uc_stack.ss_sp = alt->ss_sp;
	luc->uc_stack.ss_size = alt->ss_size;
	if ((alt->ss_flags & LX_SS_DISABLE) != 0 || alt->ss_size == 0) {
		luc->uc_stack.ss_flags = LX_SS_DISABLE;
	} else {
		luc->uc_stack.ss_flags = alt->ss_flags & LX_SS_ONSTACK;
	}
	(void) stol_sigset(&ucp->uc_sigmask, &luc->uc_sigmask);

	for (i = 0; i < ARRAY_SIZE(luc->uc_mcontext.sc_regs); i++)
		luc->uc_mcontext.sc_regs[i] = LX_REG(ucp, REG_X0 + i);
	luc->uc_mcontext.sc_sp = LX_REG(ucp, REG_SP);
	luc->uc_mcontext.sc_pc = LX_REG(ucp, REG_PC);
	luc->uc_mcontext.sc_pstate = LX_REG(ucp, REG_SPSR) & LX_PSR_NZCV;
	if (sip != NULL && (lx_sig == LX_SIGSEGV || lx_sig == LX_SIGBUS)) {
		luc->uc_mcontext.sc_fault_address = (uintptr_t)sip->si_addr;
	}

	/*
	 * Linux always writes an FPSIMD record and rt_sigreturn(2) requires
	 * one.  The zeroed record after it ends the list.
	 */
	bzero(&fpsimd, sizeof (fpsimd));
	fpsimd.head.magic = LX_FPSIMD_MAGIC;
	fpsimd.head.size = sizeof (fpsimd);
	if (ucp->uc_flags & UC_FPU) {
		fpsimd.fpsr = ucp->uc_mcontext.fpregs.fp_sr;
		fpsimd.fpcr = ucp->uc_mcontext.fpregs.fp_cr;
		bcopy(ucp->uc_mcontext.fpregs.d_fpregs, fpsimd.vregs,
		    sizeof (fpsimd.vregs));
	}
	bcopy(&fpsimd, luc->uc_mcontext.sc_reserved, sizeof (fpsimd));

	frame.fr_fp = LX_REG(ucp, REG_FP);
	frame.fr_lr = LX_REG(ucp, REG_LR);

	if (uucopy(&frame, ssp, sizeof (frame)) != 0)
		lx_sigframe_segv();

	hargs[0] = lx_sig;
	hargs[1] = (uintptr_t)&ssp->si;
	hargs[2] = (uintptr_t)&ssp->uc;
	hargs[3] = (uintptr_t)&ssp->fr_fp;
	if (lxsap->lxsa_flags & LX_SA_RESTORER) {
		hargs[4] = (uintptr_t)lxsap->lxsa_restorer;
	} else {
		hargs[4] = lx_sigtramp;
	}
}

/*
 * The checks made by Linux in restore_sigframe() and parse_user_sigframe().
 * The ESR record is ignored and any other record makes the frame invalid.
 */
static boolean_t
lx_sigframe_valid(const lx_sigcontext_t *sc, lx_fpsimd_context_t *fpsimd)
{
	boolean_t have_fpsimd = B_FALSE;
	size_t off = 0;
	const size_t limit = sizeof (sc->sc_reserved);
	lx_aarch64_ctx_t head;

	if ((sc->sc_pstate & (LX_PSR_MODE_MASK | LX_PSR_MODE32 |
	    LX_PSR_DAIF)) != 0) {
		return (B_FALSE);
	}

	for (;;) {
		if (limit - off < sizeof (head) ||
		    !IS_P2ALIGNED(off, LX_SIGCTX_ALIGN)) {
			return (B_FALSE);
		}

		bcopy(&sc->sc_reserved[off], &head, sizeof (head));
		if (limit - off < head.size)
			return (B_FALSE);

		switch (head.magic) {
		case 0:
			if (head.size != 0)
				return (B_FALSE);
			return (have_fpsimd);
		case LX_FPSIMD_MAGIC:
			if (have_fpsimd || head.size != sizeof (*fpsimd))
				return (B_FALSE);
			bcopy(&sc->sc_reserved[off], fpsimd, sizeof (*fpsimd));
			have_fpsimd = B_TRUE;
			break;
		case LX_ESR_MAGIC:
			break;
		default:
			return (B_FALSE);
		}

		if (head.size < sizeof (head))
			return (B_FALSE);
		off += head.size;
	}
}

long
lx_rt_sigreturn(void)
{
	lx_sigstack_t frame;
	lx_fpsimd_context_t fpsimd;
	lx_sigcontext_t *sc = &frame.uc.uc_mcontext;
	ucontext_t *ucp, *sigucp, *retucp;
	uintptr_t sp;
	uint_t i;

	/*
	 * Since we don't take the normal return path from this syscall, we
	 * inform the kernel that we're returning, for the sake of ptrace.
	 */
	(void) syscall(SYS_brand, B_PTRACE_SIG_RETURN);

	ucp = lx_syscall_regs();
	sp = LX_REG(ucp, REG_SP);

	/* As in Linux, the frame record is not read back. */
	if ((sp & (STACK_ALIGN - 1)) != 0 ||
	    uucopy((void *)sp, &frame, offsetof(lx_sigstack_t, fr_fp)) != 0 ||
	    !lx_sigframe_valid(sc, &fpsimd)) {
		lx_debug("lx_rt_sigreturn: bad frame at sp %p", (void *)sp);
		lx_sigframe_segv();
	}

	lx_sigreturn_find_native_context(__func__, &sigucp, &retucp,
	    sp + sizeof (lx_sigstack_t));

	for (i = 0; i < ARRAY_SIZE(sc->sc_regs); i++)
		LX_REG(sigucp, REG_X0 + i) = sc->sc_regs[i];
	LX_REG(sigucp, REG_SP) = sc->sc_sp;
	LX_REG(sigucp, REG_PC) = sc->sc_pc;
	LX_REG(sigucp, REG_SPSR) = (LX_REG(sigucp, REG_SPSR) & ~LX_PSR_NZCV) |
	    (sc->sc_pstate & LX_PSR_NZCV);

	sigucp->uc_mcontext.fpregs.fp_sr = fpsimd.fpsr;
	sigucp->uc_mcontext.fpregs.fp_cr = fpsimd.fpcr;
	bcopy(fpsimd.vregs, sigucp->uc_mcontext.fpregs.d_fpregs,
	    sizeof (fpsimd.vregs));
	sigucp->uc_flags |= UC_FPU;

	LX_SIGRETURN(&frame.uc, sigucp, sp);

	(void) ltos_sigset(&frame.uc.uc_sigmask, &sigucp->uc_sigmask);

	/*
	 * Return through lx_sigdeliver() and libc so that the signal mask
	 * and the rest of the interrupted context are restored there.
	 */
	lx_debug("lx_rt_sigreturn: calling setcontext; retucp %p\n", retucp);
	(void) setcontext(retucp);
	assert(0);

	/*NOTREACHED*/
	return (0);
}
