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
 * Harness for arm64 in-guest tests: vCPUs entered at EL1h with the MMU off,
 * running a payload loaded at MEM_LOC_PAYLOAD.
 */

#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <sys/types.h>
#include <sys/debug.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"
#include "payload_vectors.h"
#include "payload_vgic.h"

#define	TEST_MAX_VMS	4

static struct vmctx *test_vms[TEST_MAX_VMS];
static const char *test_name;

void
test_cleanup(bool is_failure)
{
	const char *keep;
	bool keep_on_fail;

	keep = getenv("KEEP_ON_FAIL");
	keep_on_fail = keep != NULL && *keep != '\0' && strcmp(keep, "0") != 0;
	for (uint_t i = 0; i < TEST_MAX_VMS; i++) {
		if (test_vms[i] == NULL)
			continue;
		if (!is_failure || !keep_on_fail)
			vm_destroy(test_vms[i]);
		else
			vm_close(test_vms[i]);
		test_vms[i] = NULL;
	}
}

static void __NORETURN
fail_finish(void)
{
	(void) printf("FAIL %s\n", test_name != NULL ? test_name : "?");
	test_cleanup(true);
	exit(EXIT_FAILURE);
}

void
test_fail(void)
{
	fail_finish();
}

void
test_fail_errno(int err, const char *msg)
{
	(void) fprintf(stderr, "%s: %s\n", msg, strerror(err));
	fail_finish();
}

void
test_fail_msg(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	(void) vfprintf(stderr, fmt, ap);
	va_end(ap);
	fail_finish();
}

void
test_fail_vmexit(const struct vm_exit *vexit)
{
	const char *hdr = "Unexpected %s exit at pc %lx\n";

	switch (vexit->exitcode) {
	case VM_EXITCODE_MMIO:
		(void) fprintf(stderr, hdr, "MMIO", vexit->pc);
		(void) fprintf(stderr, "\t%s %u bytes at %lx, data %lx\n",
		    vexit->u.mmio.read != 0 ? "read" : "write",
		    vexit->u.mmio.bytes, vexit->u.mmio.gpa,
		    vexit->u.mmio.data);
		break;
	case VM_EXITCODE_HVC:
	case VM_EXITCODE_SMC:
	case VM_EXITCODE_WFI:
	case VM_EXITCODE_UNHANDLED:
		(void) fprintf(stderr, hdr,
		    vexit->exitcode == VM_EXITCODE_HVC ? "HVC" :
		    vexit->exitcode == VM_EXITCODE_SMC ? "SMC" :
		    vexit->exitcode == VM_EXITCODE_WFI ? "WFI" : "unhandled",
		    vexit->pc);
		(void) fprintf(stderr, "\tesr %lx far %lx hpfar %lx\n",
		    vexit->u.hyp.esr, vexit->u.hyp.far, vexit->u.hyp.hpfar);
		break;
	case VM_EXITCODE_SUSPENDED:
		(void) fprintf(stderr, hdr, "suspend", vexit->pc);
		(void) fprintf(stderr, "\thow %d source %d\n",
		    vexit->u.suspended.how, vexit->u.suspended.source);
		break;
	default:
		(void) fprintf(stderr, "Unexpected exit %d at pc %lx\n",
		    vexit->exitcode, vexit->pc);
		break;
	}
	fail_finish();
}

void
test_pass(void)
{
	(void) printf("PASS %s\n", test_name);
	test_cleanup(false);
	exit(EXIT_SUCCESS);
}

static void
load_payload(struct vmctx *ctx)
{
	void *dst = vm_map_gpa(ctx, MEM_LOC_PAYLOAD, payload_size);

	if (dst == NULL)
		test_fail_msg("payload of %u bytes does not fit\n",
		    payload_size);
	bcopy(payload_data, dst, payload_size);
}

/*
 * Another VM for the test, with the payload loaded; suffix tells it from the
 * others.  test_cleanup() destroys it unless test_forget_vm() is called.
 */
struct vmctx *
test_create_vm(const char *suffix)
{
	char name[VM_MAX_NAMELEN];
	struct vmctx *ctx;
	uint_t i;

	for (i = 0; i < TEST_MAX_VMS && test_vms[i] != NULL; i++)
		;
	if (i == TEST_MAX_VMS)
		test_fail_msg("too many VMs\n");

	(void) snprintf(name, sizeof (name), "bhyve-test-%s%s-%d", test_name,
	    suffix, getpid());
	if (vm_create(name, 0) != 0)
		test_fail_errno(errno, "Could not create VM");
	if ((ctx = vm_open(name)) == NULL)
		test_fail_errno(errno, "Could not open VM");
	test_vms[i] = ctx;

	if (vm_setup_memory(ctx, MEM_SIZE_RAM, VM_MMAP_ALL) != 0)
		test_fail_errno(errno, "Could not set up memory");
	load_payload(ctx);
	return (ctx);
}

/* The caller has destroyed or closed ctx. */
void
test_forget_vm(struct vmctx *ctx)
{
	for (uint_t i = 0; i < TEST_MAX_VMS; i++) {
		if (test_vms[i] == ctx)
			test_vms[i] = NULL;
	}
}

struct vmctx *
test_initialize(const char *tname)
{
	test_name = tname;
	return (test_create_vm(""));
}

int
test_setup_vcpu(struct vcpu *vcpu, uint64_t pc)
{
	if (vm_activate_cpu(vcpu) != 0 && errno != EBUSY)
		return (errno);
	if (vm_set_register(vcpu, VM_REG_GUEST_PC, pc) != 0)
		return (errno);
	return (0);
}

uint64_t
test_get_reg(struct vcpu *vcpu, int reg)
{
	uint64_t val;

	if (vm_get_register(vcpu, reg, &val) != 0)
		test_fail_errno(errno, "Could not read register");
	return (val);
}

enum vm_exit_kind
test_run_vcpu(struct vcpu *vcpu, struct vm_entry *ventry,
    struct vm_exit *vexit)
{
	if (vm_run(vcpu, ventry, vexit) != 0)
		test_fail_errno(errno, "Failure during vcpu entry");

	/* Any pending entry action was consumed by this run. */
	ventry->cmd = VEC_DEFAULT;
	if (vexit->exitcode == VM_EXITCODE_BOGUS)
		return (VEK_REENTR);
	return (VEK_UNHANDLED);
}

/*
 * Run until the guest executes an HVC that exits to userspace, and return its
 * immediate.  Any other exit fails the test.
 */
uint16_t
test_run_to_hvc(struct vcpu *vcpu, struct vm_entry *ventry,
    struct vm_exit *vexit)
{
	while (test_run_vcpu(vcpu, ventry, vexit) == VEK_REENTR)
		;
	if (vexit->exitcode != VM_EXITCODE_HVC)
		test_fail_vmexit(vexit);
	return ((uint16_t)(vexit->u.hyp.esr & 0xffff));
}

/*
 * Check an exception reported by the payload_vectors.h handler against what
 * the architecture requires for it.
 */
void
test_check_exception(struct vcpu *vcpu, const struct vm_exit *vexit,
    uint16_t imm, const exc_expect_t *ee)
{
	const uint64_t ccase = test_get_reg(vcpu, VM_REG_GUEST_X18);
	const uint64_t insn = test_get_reg(vcpu, VM_REG_GUEST_X19);
	const uint64_t esr = test_get_reg(vcpu, VM_REG_GUEST_X20);
	const uint64_t elr = test_get_reg(vcpu, VM_REG_GUEST_X21);
	const uint64_t spsr = test_get_reg(vcpu, VM_REG_GUEST_X22);
	const uint64_t far = test_get_reg(vcpu, VM_REG_GUEST_X23);
	const uint64_t vbar = test_get_reg(vcpu, VM_REG_GUEST_VBAR_EL1);
	const uint64_t pstate = test_get_reg(vcpu, VM_REG_GUEST_PSTATE);
	uint64_t voff, mode;

	(void) printf("case %u %s: vec %u esr %lx elr %lx spsr %lx far %lx\n",
	    ee->ee_case, ee->ee_name, imm, esr, elr, spsr, far);

	switch (ee->ee_vec) {
	case VEC_HVC_CUR_SP0:
		voff = VEC_OFF_CUR_SP0;
		mode = 0x4;
		break;
	case VEC_HVC_CUR_SPX:
		voff = VEC_OFF_CUR_SPX;
		mode = 0x5;
		break;
	default:
		voff = VEC_OFF_LOWER;
		mode = 0x0;
		break;
	}

	if (ccase != ee->ee_case)
		test_fail_msg("exception in case %lu, expected %u\n", ccase,
		    ee->ee_case);
	if (imm != ee->ee_vec)
		test_fail_msg("taken to vector %u, expected %u\n", imm,
		    ee->ee_vec);
	if (vexit->pc != vbar + voff + VEC_HVC_OFF)
		test_fail_msg("handler pc %lx, vbar %lx\n", vexit->pc, vbar);
	if ((pstate & 0x3cf) != 0x3c5)
		test_fail_msg("handler pstate %lx\n", pstate);
	if (((esr >> 26) & 0x3f) != ee->ee_ec)
		test_fail_msg("ESR_EL1.EC %lx, expected %x\n",
		    (esr >> 26) & 0x3f, ee->ee_ec);
	if ((esr & (1UL << 25)) == 0)
		test_fail_msg("ESR_EL1.IL clear\n");
	if ((esr & ee->ee_iss_mask) != ee->ee_iss)
		test_fail_msg("ESR_EL1.ISS %lx, expected %x under %x\n",
		    esr & 0x1ffffff, ee->ee_iss, ee->ee_iss_mask);
	if (elr != insn + ee->ee_elr_off)
		test_fail_msg("ELR_EL1 %lx, expected %lx\n", elr,
		    insn + ee->ee_elr_off);
	if ((spsr & 0xf) != mode)
		test_fail_msg("SPSR_EL1.M %lx, expected %lx\n", spsr & 0xf,
		    mode);
	if (ee->ee_far && far != ee->ee_farval)
		test_fail_msg("FAR_EL1 %lx, expected %lx\n", far,
		    ee->ee_farval);
}

/* Read the vCPU statistic with the given description. */
uint64_t
test_get_stat(struct vcpu *vcpu, const char *desc)
{
	uint64_t *stats;
	int n;

	if ((stats = vm_get_stats(vcpu, NULL, &n)) == NULL)
		test_fail_errno(errno, "Could not read statistics");
	for (int i = 0; i < n; i++) {
		const char *d = vm_get_stat_desc(vcpu_ctx(vcpu), i);

		if (d != NULL && strcmp(d, desc) == 0)
			return (stats[i]);
	}
	test_fail_msg("no statistic \"%s\"\n", desc);
}

/* Give the VM the vGIC that payload_vgic.h describes. */
void
test_attach_vgic(struct vmctx *ctx)
{
	test_attach_vgic_n(ctx, 1);
}

/* The same, with a redistributor frame for each of n vCPUs. */
void
test_attach_vgic_n(struct vmctx *ctx, uint_t n)
{
	if (vm_attach_vgic(ctx, GICD_BASE, GICD_SIZE, GICR_BASE,
	    (size_t)n * GICR_SIZE) != 0)
		test_fail_errno(errno, "Could not attach the vGIC");
}

static void
timeout_handler(int sig __unused)
{
	static const char msg[] = "test timed out\n";

	(void) write(STDERR_FILENO, msg, sizeof (msg) - 1);
	fail_finish();
}

/* Fail the test if it has not finished in `secs` seconds. */
void
test_timeout(uint_t secs)
{
	(void) signal(SIGALRM, timeout_handler);
	(void) alarm(secs);
}

void
ventry_fulfill_mmio(const struct vm_exit *vexit, struct vm_entry *ventry,
    uint64_t data)
{
	VERIFY3U(vexit->exitcode, ==, VM_EXITCODE_MMIO);

	ventry->cmd = VEC_FULFILL_MMIO;
	bcopy(&vexit->u.mmio, &ventry->u.mmio, sizeof (struct vm_mmio));
	if (vexit->u.mmio.read != 0)
		ventry->u.mmio.data = data;
}

bool
vexit_match_mmio(const struct vm_exit *vexit, bool is_read, uint64_t addr,
    uint_t len, uint64_t *valp)
{
	if (vexit->exitcode != VM_EXITCODE_MMIO)
		return (false);
	if ((vexit->u.mmio.read != 0) != is_read ||
	    vexit->u.mmio.gpa != addr || vexit->u.mmio.bytes != len)
		return (false);
	if (valp != NULL)
		*valp = vexit->u.mmio.data;
	return (true);
}
