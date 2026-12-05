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
 * arm64 backend of the vmm: VM and vCPU contexts, guest registers, the run
 * loop and exit decoding.
 *
 * The run loop loads the vGIC list registers, masks all of DAIF, checks for
 * reasons to leave (including an interrupt queued since the load), makes the
 * VM's VMID valid on this CPU, enters the guest and unmasks DAIF again so the
 * host takes any interrupt that ended the run, then folds the list registers
 * back.  Exits that need nothing more
 * (interrupts, WFE, a retried fault) go around the loop; the rest are decoded
 * into the vm_exit for vmm.c or userspace.
 *
 * Data aborts on addresses that no memory segment covers are vGIC register
 * accesses or MMIO exits, but only when the syndrome describes the access
 * (ESR_EL2.ISV).  The guest
 * cannot make the host decode its instructions: other accesses outside guest
 * RAM get a synchronous external abort.  Trapped instructions the vmm does
 * not emulate get an undefined instruction exception, so the only guest
 * actions that reach userspace are MMIO, HVC and SMC calls that are neither
 * SMCCC architecture calls nor PSCI calls through HVC, WFI with no timer armed
 * and no vGIC, and faults the host cannot resolve.
 */

#include <sys/types.h>
#include <sys/systm.h>
#include <sys/sysmacros.h>
#include <sys/errno.h>
#include <sys/kmem.h>
#include <sys/atomic.h>
#include <sys/mman.h>
#include <sys/cpuvar.h>
#include <sys/archsystm.h>
#include <sys/controlregs.h>
#include <sys/trap.h>
#include <sys/fp.h>
#include <asm/controlregs.h>
#include <asm/hypregs.h>

#include <sys/vmm.h>
#include <sys/vmm_kernel.h>
#include <sys/vmm_vm.h>

#include "vmm_hyp.h"
#include "vmm_vgic.h"

typedef struct vmm_arm64_vm {
	struct vm		*av_vm;
	volatile uint64_t	av_vmid;
	uint64_t		av_tlb_gen;
	uint64_t		av_baddr;
	uint64_t		av_cntvoff;
	vgic_t			*av_vgic;
} vmm_arm64_vm_t;

typedef struct vmm_arm64_mmio {
	bool		am_pending;
	uint8_t		am_bytes;
	bool		am_read;
	bool		am_sse;
	bool		am_sf;
	uint8_t		am_srt;
	uint64_t	am_gpa;
	uint64_t	am_data;
	uint64_t	am_pc;
} vmm_arm64_mmio_t;

typedef enum vmm_arm64_stat {
	VS_EXIT,
	VS_EXIT_IRQ,
	VS_EXIT_VGIC,
	VS_EXIT_SYNC,
	VS_EXIT_SERROR,
	VS_WFI,
	VS_WFE,
	VS_HVC,
	VS_SMC,
	VS_SMCCC,
	VS_PSCI,
	VS_SYSREG,
	VS_MMIO,
	VS_PAGING,
	VS_EXEC_ENABLE,
	VS_CM_SKIP,
	VS_INJECT_UNDEF,
	VS_INJECT_ABORT,
	VS_VGIC_MMIO,
	VS_VGIC_RELOAD,
	VS_WFI_WAKE,
	VS_MAX
} vmm_arm64_stat_t;

static const char *vmm_arm64_stat_names[VS_MAX] = {
	[VS_EXIT] = "guest exits",
	[VS_EXIT_IRQ] = "guest exits for an IRQ or FIQ",
	[VS_EXIT_VGIC] = "IRQ exits for vGIC maintenance or a guest timer",
	[VS_EXIT_SYNC] = "guest exits for a synchronous exception",
	[VS_EXIT_SERROR] = "guest exits for an SError",
	[VS_WFI] = "WFI traps",
	[VS_WFE] = "WFE traps",
	[VS_HVC] = "HVC traps",
	[VS_SMC] = "SMC traps",
	[VS_SMCCC] = "SMCCC calls handled in the kernel",
	[VS_PSCI] = "PSCI calls",
	[VS_SYSREG] = "system register traps emulated",
	[VS_MMIO] = "MMIO exits",
	[VS_PAGING] = "stage-2 faults on guest RAM",
	[VS_EXEC_ENABLE] = "execute permissions granted",
	[VS_CM_SKIP] = "cache maintenance on MMIO skipped",
	[VS_INJECT_UNDEF] = "undefined instruction exceptions injected",
	[VS_INJECT_ABORT] = "external aborts injected",
	[VS_VGIC_MMIO] = "vGIC register accesses",
	[VS_VGIC_RELOAD] = "list registers reloaded before entry",
	[VS_WFI_WAKE] = "WFI ended by a vGIC interrupt",
};

typedef struct vmm_arm64_vcpu {
	hypctx_t		ac_hc;
	vmm_arm64_vm_t		*ac_vm;
	struct vcpu		*ac_vcpu;
	int			ac_vcpuid;
	vmm_arm64_mmio_t	ac_mmio;
	vgic_cpu_t		*ac_vgic;
	uint64_t		ac_stats[VS_MAX];
} vmm_arm64_vcpu_t;

#define	VS_INC(ac, s)	((ac)->ac_stats[(s)]++)

#define	VBAR_EL1_MASK		(~0x7ffUL)
#define	VEC_CUR_SP0		0x000
#define	VEC_CUR_SPX		0x200
#define	VEC_LOWER_A64		0x400

#define	PSR_PAN			(1UL << 22)
#define	PSR_DIT			(1UL << 24)
#define	PSR_SSBS		(1UL << 12)

#define	ID_FIELD(v, s)		(((v) >> (s)) & 0xf)

#define	PSTATE_ALLOWED	(PSR_N | PSR_Z | PSR_C | PSR_V | (1U << 25) | \
	(1U << 24) | (1U << 23) | (1U << 22) | (1U << 12) | (3U << 10) | \
	PSR_D | PSR_A | PSR_I | PSR_F | PSR_M_MASK)

static uint_t vmm_arm64_nvms;
static kmutex_t vmm_arm64_lock;

int
vmm_arm64_init(void)
{
	int err;

	mutex_init(&vmm_arm64_lock, NULL, MUTEX_DEFAULT, NULL);
	if ((err = vmm_vtimer_init()) != 0)
		goto fail;
	if ((err = vmm_vmid_init()) != 0)
		goto fail;
	if ((err = vmm_sysreg_init()) != 0)
		goto fail_vmid;
	if ((err = vmm_hyp_init()) != 0)
		goto fail_sysreg;
	if ((err = vmm_smccc_init()) != 0)
		goto fail_hyp;
	if ((err = vmm_vgic_init()) != 0)
		goto fail_hyp;
	return (0);

fail_hyp:
	vmm_hyp_fini();
fail_sysreg:
	vmm_sysreg_fini();
fail_vmid:
	vmm_vmid_fini();
fail:
	mutex_destroy(&vmm_arm64_lock);
	return (err);
}

void
vmm_arm64_cleanup(void)
{
	vmm_vgic_fini();
	vmm_hyp_fini();
	vmm_sysreg_fini();
	vmm_vmid_fini();
	mutex_destroy(&vmm_arm64_lock);
}

void *
vmm_arm64_vminit(struct vm *vm)
{
	vmm_arm64_vm_t *av;
	struct vmspace *vms = vm_get_vmspace(vm);

	av = kmem_zalloc(sizeof (*av), KM_SLEEP);
	av->av_vm = vm;
	av->av_baddr = vmspace_table_root(vms) & VTTBR_BADDR_MASK;
	av->av_cntvoff = read_cntpct();
	av->av_vgic = vmm_vgic_create(vm_get_maxcpus(vm));

	/* The VMID width tunable applies whenever no VM exists. */
	mutex_enter(&vmm_arm64_lock);
	if (vmm_arm64_nvms++ == 0)
		vmm_vmid_reset();
	mutex_exit(&vmm_arm64_lock);

	return (av);
}

void
vmm_arm64_vmcleanup(void *arg)
{
	vmm_arm64_vm_t *av = arg;

	vmm_vmid_release(av->av_vmid);
	vmm_vgic_destroy(av->av_vgic);
	mutex_enter(&vmm_arm64_lock);
	VERIFY3U(vmm_arm64_nvms, >, 0);
	vmm_arm64_nvms--;
	mutex_exit(&vmm_arm64_lock);
	kmem_free(av, sizeof (*av));
}

void *
vmm_arm64_vcpu_init(void *vmi, struct vcpu *vcpu, int vcpuid)
{
	vmm_arm64_vm_t *av = vmi;
	vmm_arm64_vcpu_t *ac;

	ac = kmem_zalloc(sizeof (*ac), KM_SLEEP);
	ac->ac_vm = av;
	ac->ac_vcpu = vcpu;
	ac->ac_vcpuid = vcpuid;
	vmm_reset_vcpu(&ac->ac_hc, vcpuid, av->av_cntvoff);
	ac->ac_vgic = vmm_vgic_cpu_create(av->av_vgic, vcpu, &ac->ac_hc,
	    (uint16_t)vcpuid);
	vmm_vgic_cpu_reset(ac->ac_vgic, &ac->ac_hc);
	return (ac);
}

/*
 * PSCI CPU_ON, on the vCPU's own thread: the state of a cold reset, with
 * execution starting at pc and ctxid in x0.  The vCPU holds no list registers
 * outside its run loop.
 */
void
vmm_arm64_power_on(void *arg, uint64_t pc, uint64_t ctxid)
{
	vmm_arm64_vcpu_t *ac = arg;
	hypctx_t *hc = &ac->ac_hc;

	ASSERT0(hc->hc_ich_nlr);
	vmm_reset_vcpu(hc, ac->ac_vcpuid, ac->ac_vm->av_cntvoff);
	vmm_vgic_cpu_reset(ac->ac_vgic, hc);
	bzero(&ac->ac_mmio, sizeof (ac->ac_mmio));
	hc->hc_pc = pc;
	hc->hc_x[0] = ctxid;
}

void
vmm_arm64_vcpu_cleanup(void *arg)
{
	vmm_arm64_vcpu_t *ac = arg;

	vmm_vgic_cpu_destroy(ac->ac_vgic);
	kmem_free(ac, sizeof (*ac));
}

static uint64_t *
vmm_arm64_regp(vmm_arm64_vcpu_t *ac, int reg)
{
	hypctx_t *hc = &ac->ac_hc;

	if (reg >= VM_REG_GUEST_X0 && reg <= VM_REG_GUEST_X30)
		return (&hc->hc_x[reg - VM_REG_GUEST_X0]);

	switch (reg) {
	case VM_REG_GUEST_SP_EL0:
		return (&hc->hc_sp_el0);
	case VM_REG_GUEST_SP_EL1:
		return (&hc->hc_sp_el1);
	case VM_REG_GUEST_PC:
		return (&hc->hc_pc);
	case VM_REG_GUEST_PSTATE:
		return (&hc->hc_pstate);
	case VM_REG_GUEST_ELR_EL1:
		return (&hc->hc_elr_el1);
	case VM_REG_GUEST_SPSR_EL1:
		return (&hc->hc_spsr_el1);
	case VM_REG_GUEST_SCTLR_EL1:
		return (&hc->hc_sctlr_el1);
	case VM_REG_GUEST_TTBR0_EL1:
		return (&hc->hc_ttbr0_el1);
	case VM_REG_GUEST_TTBR1_EL1:
		return (&hc->hc_ttbr1_el1);
	case VM_REG_GUEST_TCR_EL1:
		return (&hc->hc_tcr_el1);
	case VM_REG_GUEST_MAIR_EL1:
		return (&hc->hc_mair_el1);
	case VM_REG_GUEST_AMAIR_EL1:
		return (&hc->hc_amair_el1);
	case VM_REG_GUEST_VBAR_EL1:
		return (&hc->hc_vbar_el1);
	case VM_REG_GUEST_ESR_EL1:
		return (&hc->hc_esr_el1);
	case VM_REG_GUEST_FAR_EL1:
		return (&hc->hc_far_el1);
	case VM_REG_GUEST_AFSR0_EL1:
		return (&hc->hc_afsr0_el1);
	case VM_REG_GUEST_AFSR1_EL1:
		return (&hc->hc_afsr1_el1);
	case VM_REG_GUEST_CONTEXTIDR_EL1:
		return (&hc->hc_contextidr_el1);
	case VM_REG_GUEST_CPACR_EL1:
		return (&hc->hc_cpacr_el1);
	case VM_REG_GUEST_CNTKCTL_EL1:
		return (&hc->hc_cntkctl_el1);
	case VM_REG_GUEST_PAR_EL1:
		return (&hc->hc_par_el1);
	case VM_REG_GUEST_TPIDR_EL0:
		return (&hc->hc_tpidr_el0);
	case VM_REG_GUEST_TPIDRRO_EL0:
		return (&hc->hc_tpidrro_el0);
	case VM_REG_GUEST_TPIDR_EL1:
		return (&hc->hc_tpidr_el1);
	case VM_REG_GUEST_CSSELR_EL1:
		return (&hc->hc_csselr_el1);
	case VM_REG_GUEST_MPIDR_EL1:
		return (&hc->hc_vmpidr);
	default:
		return (NULL);
	}
}

int
vmm_arm64_getreg(void *arg, int reg, uint64_t *valp)
{
	uint64_t *regp = vmm_arm64_regp(arg, reg);

	if (regp == NULL)
		return (EINVAL);
	*valp = *regp;
	return (0);
}

int
vmm_arm64_setreg(void *arg, int reg, uint64_t val)
{
	uint64_t *regp = vmm_arm64_regp(arg, reg);

	if (regp == NULL || reg == VM_REG_GUEST_MPIDR_EL1)
		return (EINVAL);

	/* Only AArch64 EL0 and EL1 are valid guest modes. */
	if (reg == VM_REG_GUEST_PSTATE) {
		uint64_t m = val & PSR_M_MASK;

		if ((val & ~(uint64_t)PSTATE_ALLOWED) != 0)
			return (EINVAL);
		if (m != PSR_M_EL0t && m != PSR_M_EL1t && m != PSR_M_EL1h)
			return (EINVAL);
	}
	if (reg == VM_REG_GUEST_CSSELR_EL1)
		val &= 0xf;
	*regp = val;
	return (0);
}

static uint64_t
vmm_arm64_xreg(const hypctx_t *hc, uint_t r)
{
	return (r == 31 ? 0 : hc->hc_x[r]);
}

static void
vmm_arm64_hyp_exit(const hypctx_t *hc, struct vm_exit *vme, int code,
    uint64_t pc, int len)
{
	const uint64_t ec = ESR_EC(hc->hc_esr);
	const uint64_t iss = ESR_ISS(hc->hc_esr);
	const uint64_t fsc = ISS_XA_FSC_TYPE(iss);

	vme->exitcode = code;
	vme->pc = pc;
	vme->inst_length = len;
	vme->u.hyp.esr = hc->hc_esr;
	vme->u.hyp.far = 0;
	vme->u.hyp.hpfar = 0;

	/*
	 * Outside a stage-2 abort FAR_EL2 can hold a host kernel address and
	 * HPFAR_EL2 another guest's IPA.
	 */
	if (ec != T_DATA_ABORT && ec != T_INSTRUCTION_ABORT)
		return;
	if ((iss & ISS_XA_FNV) == 0)
		vme->u.hyp.far = hc->hc_far;
	if ((iss & ISS_XA_EA) == 0 && (fsc == FSC_TYPE_TRANS ||
	    fsc == FSC_TYPE_ACCESS || fsc == FSC_TYPE_PERM))
		vme->u.hyp.hpfar = hc->hc_hpfar;
}

static void
vmm_arm64_unhandled(const hypctx_t *hc, struct vm_exit *vme)
{
	vmm_arm64_hyp_exit(hc, vme, VM_EXITCODE_UNHANDLED, hc->hc_pc, 0);
}

/*
 * Take a synchronous exception to the guest's EL1 at the instruction at
 * hc_pc, as the hardware would: ELR_EL1, SPSR_EL1, ESR_EL1 and (for aborts)
 * FAR_EL1 describe it, and the guest resumes at its vector in EL1h with
 * DAIF masked.
 */
static void
vmm_arm64_inject(vmm_arm64_vcpu_t *ac, uint64_t esr, bool far_valid,
    uint64_t far)
{
	hypctx_t *hc = &ac->ac_hc;
	const uint64_t pstate = hc->hc_pstate;
	uint64_t off, npstate;

	switch (pstate & PSR_M_MASK) {
	case PSR_M_EL1t:
		off = VEC_CUR_SP0;
		break;
	case PSR_M_EL1h:
		off = VEC_CUR_SPX;
		break;
	default:
		off = VEC_LOWER_A64;
		break;
	}

	hc->hc_elr_el1 = hc->hc_pc;
	hc->hc_spsr_el1 = pstate;
	hc->hc_esr_el1 = esr;
	if (far_valid)
		hc->hc_far_el1 = far;

	npstate = (pstate & (PSR_N | PSR_Z | PSR_C | PSR_V | PSR_DIT)) |
	    PSR_D | PSR_A | PSR_I | PSR_F | PSR_M_EL1h;
	if (ID_FIELD(vmm_sysreg_guest_id(7, 1), 20) != 0 &&
	    (hc->hc_sctlr_el1 & SCTLR_EL1_SPAN) == 0)
		npstate |= PSR_PAN;
	if (ID_FIELD(vmm_sysreg_guest_id(4, 1), 4) != 0 &&
	    (hc->hc_sctlr_el1 & SCTLR_EL1_DSSBS) != 0)
		npstate |= PSR_SSBS;
	hc->hc_pstate = npstate;
	hc->hc_pc = (hc->hc_vbar_el1 & VBAR_EL1_MASK) + off;
}

static void
vmm_arm64_inject_undef(vmm_arm64_vcpu_t *ac)
{
	VS_INC(ac, VS_INJECT_UNDEF);
	vmm_arm64_inject(ac, (ESR_EC_UNKNOWN << ESR_EC_SHIFT) | ESR_IL_MASK,
	    false, 0);
}

/*
 * A synchronous external abort for an access the guest made at FAR_EL2
 * outside its RAM.
 */
static void
vmm_arm64_inject_abort(vmm_arm64_vcpu_t *ac, uint64_t ec)
{
	hypctx_t *hc = &ac->ac_hc;
	const bool el0 = (hc->hc_pstate & PSR_M_MASK) == PSR_M_EL0t;
	uint64_t esr;

	if (ec == T_INSTRUCTION_ABORT) {
		esr = (el0 ? ESR_EC_IABT_LOW : ESR_EC_IABT_CUR) <<
		    ESR_EC_SHIFT;
	} else {
		esr = (el0 ? ESR_EC_DABT_LOW : ESR_EC_DABT_CUR) <<
		    ESR_EC_SHIFT;
		esr |= ESR_ISS(hc->hc_esr) & ISS_DA_WNR;
	}
	VS_INC(ac, VS_INJECT_ABORT);
	vmm_arm64_inject(ac, esr | ESR_IL_MASK | FSC_SYNC_EXT_ABORT, true,
	    hc->hc_far);
}

static void
vmm_arm64_mmio_exit(const vmm_arm64_mmio_t *am, struct vm_exit *vme)
{
	vme->exitcode = VM_EXITCODE_MMIO;
	vme->pc = am->am_pc;
	vme->inst_length = 0;
	vme->u.mmio.bytes = am->am_bytes;
	vme->u.mmio.read = am->am_read ? 1 : 0;
	vme->u.mmio.gpa = am->am_gpa;
	vme->u.mmio.data = am->am_read ? 0 : am->am_data;
}

static uint64_t
vmm_arm64_mask(uint8_t bytes)
{
	return (bytes == 8 ? UINT64_MAX : (1UL << (bytes * 8)) - 1);
}

/* Complete a load: put data in the target register as the load would have. */
static void
vmm_arm64_mmio_load(hypctx_t *hc, const vmm_arm64_mmio_t *am, uint64_t data)
{
	const uint_t bits = am->am_bytes * 8;
	uint64_t val = data & vmm_arm64_mask(am->am_bytes);

	if (am->am_srt == 31)
		return;
	if (am->am_sse && bits < 64 && (val & (1UL << (bits - 1))) != 0)
		val |= ~vmm_arm64_mask(am->am_bytes);
	if (!am->am_sf)
		val &= UINT32_MAX;
	hc->hc_x[am->am_srt] = val;
}

/*
 * Decode a stage-2 data or instruction abort.  Returns true if the exit goes
 * out to vmm.c or userspace, false to re-enter the guest.
 */
static bool
vmm_arm64_abort(vmm_arm64_vcpu_t *ac, struct vm_exit *vme, uint64_t ec)
{
	hypctx_t *hc = &ac->ac_hc;
	vmm_arm64_mmio_t *am = &ac->ac_mmio;
	const uint64_t iss = ESR_ISS(hc->hc_esr);
	const uint64_t fsc = ISS_XA_FSC_TYPE(iss);
	uint64_t gpa;

	if ((iss & ISS_XA_EA) != 0 || (fsc != FSC_TYPE_TRANS &&
	    fsc != FSC_TYPE_ACCESS && fsc != FSC_TYPE_PERM)) {
		vmm_arm64_unhandled(hc, vme);
		return (true);
	}

	gpa = HPFAR_EL2_IPA(hc->hc_hpfar) | (hc->hc_far & PAGEOFFSET);
	if (gpa >= VMM_IPA_SIZE) {
		vmm_arm64_inject_abort(ac, ec);
		return (false);
	}

	if (vm_mem_allocated(ac->ac_vcpu, gpa)) {
		int ftype;

		if (ec == T_INSTRUCTION_ABORT && (iss & ISS_XA_S1PTW) == 0)
			ftype = PROT_EXEC;
		else if ((iss & (ISS_XA_S1PTW | ISS_DA_CM)) != 0)
			ftype = PROT_READ;
		else if ((iss & ISS_DA_WNR) != 0)
			ftype = PROT_WRITE;
		else
			ftype = PROT_READ;

		VS_INC(ac, VS_PAGING);
		vme->exitcode = VM_EXITCODE_PAGING;
		vme->pc = hc->hc_pc;
		vme->inst_length = 0;
		vme->u.paging.gpa = gpa & ~(uint64_t)PAGEOFFSET;
		vme->u.paging.fault_type = ftype;
		return (true);
	}

	/* Cache maintenance by VA on MMIO has nothing to maintain. */
	if (ec == T_DATA_ABORT && (iss & ISS_DA_CM) != 0 &&
	    (iss & ISS_XA_S1PTW) == 0) {
		VS_INC(ac, VS_CM_SKIP);
		hc->hc_pc += 4;
		return (false);
	}

	if (ec != T_DATA_ABORT || (iss & ISS_DA_ISV) == 0 ||
	    (iss & (ISS_XA_FNV | ISS_XA_S1PTW)) != 0) {
		vmm_arm64_inject_abort(ac, ec);
		return (false);
	}

	am->am_pending = true;
	am->am_bytes = 1U << ISS_DA_SAS(iss);
	am->am_read = (iss & ISS_DA_WNR) == 0;
	am->am_sse = (iss & ISS_DA_SSE) != 0;
	am->am_sf = (iss & ISS_DA_SF) != 0;
	am->am_srt = ISS_DA_SRT(iss);
	am->am_gpa = gpa;
	am->am_pc = hc->hc_pc;
	am->am_data = am->am_read ? 0 :
	    vmm_arm64_xreg(hc, am->am_srt) & vmm_arm64_mask(am->am_bytes);

	if (vmm_vgic_mmio(ac->ac_vgic, gpa, am->am_bytes, !am->am_read,
	    &am->am_data)) {
		if (am->am_read)
			vmm_arm64_mmio_load(hc, am, am->am_data);
		am->am_pending = false;
		VS_INC(ac, VS_VGIC_MMIO);
		hc->hc_pc += 4;
		return (false);
	}
	VS_INC(ac, VS_MMIO);
	vmm_arm64_mmio_exit(am, vme);
	return (true);
}

/*
 * Decode a synchronous exit.  Returns true if the exit goes out to vmm.c or
 * userspace, false to re-enter the guest.
 */
static bool
vmm_arm64_sync(vmm_arm64_vcpu_t *ac, struct vm_exit *vme)
{
	hypctx_t *hc = &ac->ac_hc;
	const uint64_t ec = ESR_EC(hc->hc_esr);

	switch (ec) {
	case T_HVC:
		/* ELR_EL2 already points past the HVC. */
		VS_INC(ac, VS_HVC);
		if (vmm_smccc_call(hc)) {
			VS_INC(ac, VS_SMCCC);
			return (false);
		}
		switch (vmm_psci_call(hc, ac->ac_vcpu)) {
		case VPSCI_DONE:
			VS_INC(ac, VS_PSCI);
			return (false);
		case VPSCI_OFF:
			/* vm_run() waits for the next CPU_ON. */
			VS_INC(ac, VS_PSCI);
			vme->exitcode = VM_EXITCODE_BOGUS;
			vme->pc = hc->hc_pc;
			vme->inst_length = 0;
			return (true);
		default:
			break;
		}
		vmm_arm64_hyp_exit(hc, vme, VM_EXITCODE_HVC, hc->hc_pc - 4, 4);
		return (true);
	case T_MONITOR_CALL:
		VS_INC(ac, VS_SMC);
		hc->hc_pc += 4;
		if (vmm_smccc_call(hc)) {
			VS_INC(ac, VS_SMCCC);
			return (false);
		}
		vmm_arm64_hyp_exit(hc, vme, VM_EXITCODE_SMC, hc->hc_pc - 4, 4);
		return (true);
	case T_WFx:
		switch (ISS_WFX_TI(ESR_ISS(hc->hc_esr))) {
		case ISS_WFX_TI_WFI:
			VS_INC(ac, VS_WFI);
			vmm_arm64_hyp_exit(hc, vme, VM_EXITCODE_WFI,
			    hc->hc_pc, 4);
			hc->hc_pc += 4;
			return (true);
		case ISS_WFX_TI_WFE:
			/* Nothing to wait for yet */
			VS_INC(ac, VS_WFE);
			hc->hc_pc += 4;
			return (false);
		default:
			/*
			 * WFIT and WFET trap only when the CPU would sleep, and
			 * may complete at any time, so a trapped one completes.
			 */
			hc->hc_pc += 4;
			return (false);
		}
	case T_SYSTEM_REGISTER:
		if (vmm_sysreg_access(hc, ESR_ISS(hc->hc_esr)) == VSR_DONE) {
			VS_INC(ac, VS_SYSREG);
			hc->hc_pc += 4;
		} else {
			vmm_arm64_inject_undef(ac);
		}
		return (false);
	case T_DATA_ABORT:
	case T_INSTRUCTION_ABORT:
		return (vmm_arm64_abort(ac, vme, ec));
	default:
		/*
		 * Everything else that reaches EL2 is a trapped feature the
		 * guest was told is absent: SVE, SME, pointer authentication,
		 * LS64 and the like.
		 */
		vmm_arm64_inject_undef(ac);
		return (false);
	}
}

/*
 * Run the vCPU from pc until an exit needs handling outside this loop.
 * Returns 0 with the exit in vm_exitinfo(), or an errno.
 */
int
vmm_arm64_run(void *arg, uint64_t pc)
{
	vmm_arm64_vcpu_t *ac = arg;
	vmm_arm64_vm_t *av = ac->ac_vm;
	hypctx_t *hc = &ac->ac_hc;
	struct vcpu *vcpu = ac->ac_vcpu;
	struct vm_exit *vme = vm_exitinfo(vcpu);
	vm_client_t *vmc = vm_get_vmclient(vcpu);
	vgic_cpu_t *vc = ac->ac_vgic;

	hc->hc_pc = pc;
	for (;;) {
		uint64_t daif, gen, vmid, exit;
		processorid_t cpu;
		bool flush;
		int err;

		hc->hc_vt_vgic = vc->vc_vgic->vg_attached;
		hc->hc_vt_lines = (uint8_t)vmm_vtimer_lines(hc);
		vmm_vgic_flush(vc, hc->hc_vt_lines);

		daif = read_daif();
		set_daif(DAIF_SETCLEAR_ALL);

		if (vcpu_entry_bailout_checks(vcpu, hc->hc_pc)) {
			write_daif(daif);
			vmm_vgic_sync(vc);
			return (0);
		}

		/* Something was queued after the flush; flush again. */
		membar_consumer();
		if (vmm_vgic_stale(vc)) {
			write_daif(daif);
			vmm_vgic_sync(vc);
			VS_INC(ac, VS_VGIC_RELOAD);
			continue;
		}

		/* The traps and ID registers were set up for the CPUs seen. */
		cpu = CPU->cpu_id;
		hc->hc_host = vmm_hyp_host(cpu);
		if ((hc->hc_host->hh_mpam & HYP_MPAM_SURVEYED) == 0) {
			write_daif(daif);
			vmm_vgic_sync(vc);
			return (ENXIO);
		}

		err = vmm_vmid_activate(&av->av_vmid, cpu, &vmid);
		if (err != 0) {
			write_daif(daif);
			vmm_vgic_sync(vc);
			return (err);
		}

		gen = vmc_table_enter(vmc);
		flush = gen != av->av_tlb_gen;

		vcpu_ustate_change(vcpu, VU_RUN);
		fpu_guest_start(&hc->hc_fp);
		exit = vmm_hyp_run(hc, av->av_baddr | VTTBR_VMID(vmid), flush);
		fpu_guest_stop(&hc->hc_fp);
		if (flush && av->av_tlb_gen < gen)
			av->av_tlb_gen = gen;

		write_daif(daif);
		vmc_table_exit(vmc);
		vcpu_ustate_change(vcpu, VU_EMU_KERN);
		vmm_vgic_sync(vc);

		bzero(&vme->u, sizeof (vme->u));
		VS_INC(ac, VS_EXIT);
		switch (exit) {
		case HYP_EXIT_IRQ:
		case HYP_EXIT_FIQ:
			VS_INC(ac, VS_EXIT_IRQ);
			if (hc->hc_ich_misr != 0 || (vmm_vtimer_lines(hc) &
			    ~(uint_t)hc->hc_vt_lines) != 0)
				VS_INC(ac, VS_EXIT_VGIC);
			continue;
		case HYP_EXIT_SERROR:
			/* The next bailout check reports the suspension. */
			VS_INC(ac, VS_EXIT_SERROR);
			(void) vm_suspend(vcpu_vm(vcpu), VM_SUSPEND_ERROR,
			    ac->ac_vcpuid);
			continue;
		case HYP_EXIT_SYNC:
			VS_INC(ac, VS_EXIT_SYNC);
			if (vmm_arm64_sync(ac, vme))
				return (0);
			continue;
		default:
			vmm_arm64_unhandled(hc, vme);
			return (0);
		}
	}
}

/*
 * Complete the MMIO access the vCPU is stopped on.  For a read the result
 * lands in the target register the way the load would have left it.
 */
int
vmm_arm64_mmio_fulfill(void *arg, const struct vm_mmio *mmio)
{
	vmm_arm64_vcpu_t *ac = arg;
	vmm_arm64_mmio_t *am = &ac->ac_mmio;
	hypctx_t *hc = &ac->ac_hc;

	if (!am->am_pending || mmio->gpa != am->am_gpa ||
	    mmio->bytes != am->am_bytes || (mmio->read != 0) != am->am_read)
		return (EINVAL);

	if (am->am_read)
		vmm_arm64_mmio_load(hc, am, mmio->data);
	am->am_pending = false;
	return (0);
}

void
vmm_arm64_mmio_discard(void *arg)
{
	vmm_arm64_vcpu_t *ac = arg;

	ac->ac_mmio.am_pending = false;
}

/*
 * If an MMIO access is still waiting for userspace, fill in its exit again
 * and return true.
 */
bool
vmm_arm64_mmio_pending(void *arg, struct vm_exit *vme)
{
	vmm_arm64_vcpu_t *ac = arg;

	if (!ac->ac_mmio.am_pending)
		return (false);
	bzero(&vme->u, sizeof (vme->u));
	vmm_arm64_mmio_exit(&ac->ac_mmio, vme);
	return (true);
}

static void
vmm_arm64_exec_enable(void *arg, pfn_t pfn, uint64_t *ptep)
{
	bool *enabledp = arg;

	*enabledp = vmm_s2pt_enable_exec(ptep, pfn);
}

/*
 * Resolve an instruction fetch fault on guest RAM: map the page if needed and
 * let the guest execute it.  Returns 0 to resume the guest.
 */
int
vmm_arm64_exec_fault(void *arg, vm_client_t *vmc, uint64_t gpa)
{
	vmm_arm64_vcpu_t *ac = arg;
	bool enabled = false;
	int err;

	err = vmc_fault_apply(vmc, gpa, PROT_EXEC, vmm_arm64_exec_enable,
	    &enabled);
	if (err != 0 || !enabled)
		return (err != 0 ? err : EFAULT);

	/* This CPU's TLB may hold the entry with XN set. */
	ac->ac_hc.hc_tlbi_ipa = (gpa >> PAGESHIFT) | HC_TLBI_VALID;
	VS_INC(ac, VS_EXEC_ENABLE);
	return (0);
}

/*
 * The guest has executed WFI.  Returns true, with the time the vCPU may sleep
 * until, if a guest timer will end the wait.  *vgicp says whether a vGIC
 * interrupt can also end it (vmm_arm64_wfi_wake()).  With a vGIC, a timer
 * that has expired already raises its interrupt, so only later ones count.
 */
bool
vmm_arm64_wfi_deadline(void *arg, hrtime_t *deadlinep, bool *vgicp)
{
	vmm_arm64_vcpu_t *ac = arg;

	*vgicp = ac->ac_vgic->vc_vgic->vg_attached;
	return (vmm_vtimer_deadline(&ac->ac_hc, *vgicp, deadlinep));
}

/* Called with the vCPU lock held: should the WFI end now? */
bool
vmm_arm64_wfi_wake(void *arg)
{
	vmm_arm64_vcpu_t *ac = arg;
	hypctx_t *hc = &ac->ac_hc;

	if (!vmm_vgic_wake(ac->ac_vgic, vmm_vtimer_lines(hc)))
		return (false);
	VS_INC(ac, VS_WFI_WAKE);
	return (true);
}

int
vmm_arm64_vgic_attach(void *arg, const struct vm_vgic_descr *d)
{
	vmm_arm64_vm_t *av = arg;

	return (vmm_vgic_attach(av->av_vgic, d));
}

int
vmm_arm64_vgic_irq(void *arg, uint32_t irq, enum vm_irq_op op)
{
	vmm_arm64_vm_t *av = arg;

	return (vmm_vgic_line(av->av_vgic, irq, op));
}

int
vmm_arm64_vgic_msi(void *arg, uint64_t addr, uint64_t msg)
{
	vmm_arm64_vm_t *av = arg;

	return (vmm_vgic_msi(av->av_vgic, addr, msg));
}

/* Copy out the vCPU's statistics.  Returns the number of entries. */
uint_t
vmm_arm64_stats(void *arg, uint64_t *buf, uint_t nbuf)
{
	vmm_arm64_vcpu_t *ac = arg;
	const uint_t n = MIN(nbuf, VS_MAX);

	bcopy(ac->ac_stats, buf, n * sizeof (uint64_t));
	return (n);
}

const char *
vmm_arm64_stat_name(uint_t idx)
{
	return (idx < VS_MAX ? vmm_arm64_stat_names[idx] : NULL);
}
