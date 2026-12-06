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

#include <errno.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"
#include "payload_vectors.h"
#include "payload_vgic.h"

#define	IPA_SIZE	(1UL << 39)

static void
expect(int ret, int want, const char *what)
{
	const int err = (ret == 0) ? 0 : errno;

	(void) printf("%s: %s\n", what, err == 0 ? "ok" : strerror(err));
	if (err != want)
		test_fail_msg("%s: expected %s\n", what,
		    want == 0 ? "success" : strerror(want));
}

static int
attach(struct vmctx *ctx, uint32_t version, uint64_t ds, uint64_t dlen,
    uint64_t rs, uint64_t rlen)
{
	struct vm_vgic_descr vd;

	bzero(&vd, sizeof (vd));
	vd.vgd_version = version;
	vd.vgd_dist_start = ds;
	vd.vgd_dist_size = dlen;
	vd.vgd_redist_start = rs;
	vd.vgd_redist_size = rlen;
	return (ioctl(vm_get_device_fd(ctx), VM_ATTACH_VGIC, &vd));
}

static const exc_expect_t ldp_case = {
	1, "LDP from GICD", VEC_HVC_CUR_SPX, 0x25, 0x3f, 0x10, true, GICD_BASE
};

/*
 * The vGIC ioctls reject what is out of range, and the guest's accesses at
 * the edges of the registers are ignored, refused or passed to userspace.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	static const uint32_t bad_irqs[] = { 0, 31, 1020, 1023, UINT32_MAX };
	static const struct {
		const char	*name;
		int		reg;
		uint64_t	want;
	} res[] = {
		{ "halfword GICD_CTLR", VM_REG_GUEST_X1, 0 },
		{ "GICR_ISENABLER0", VM_REG_GUEST_X2, 0xffff },
		{ "GICD_ISPENDR31", VM_REG_GUEST_X3, 0 },
		{ "GICR_ISPENDR0", VM_REG_GUEST_X13, 0 },
		{ "SETSPI 40", VM_REG_GUEST_X4, 0x100 },
		{ "CLRSPI 40", VM_REG_GUEST_X5, 0 },
		{ "priority 1019", VM_REG_GUEST_X6, 0xf8 },
		{ "IPRIORITYR255", VM_REG_GUEST_X7, 0 },
		{ "IROUTER1019", VM_REG_GUEST_X8, 0xff00ffffffUL },
		{ "IROUTER1020", VM_REG_GUEST_X10, 0 },
		{ "GICD_TYPER", VM_REG_GUEST_X11, GICD_TYPER_VAL },
		{ "past the last frame", VM_REG_GUEST_X12, 0xabc },
	};
	struct vmctx *ctx;
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	uint16_t imm;
	int err;

	test_timeout(60);
	ctx = test_initialize(test_suite_name);

	expect(vm_assert_irq(ctx, 40), ENXIO, "assert before attach");
	expect(vm_raise_msi(ctx, GICD_BASE + 0x40, 40), ENXIO,
	    "MSI before attach");
	expect(attach(ctx, 2, GICD_BASE, GICD_SIZE, GICR_BASE, GICR_SIZE),
	    EINVAL, "GICv2");
	expect(attach(ctx, VM_VGIC_V3, GICD_BASE, 2 * GICD_SIZE, GICR_BASE,
	    GICR_SIZE), EINVAL, "distributor size");
	expect(attach(ctx, VM_VGIC_V3, GICD_BASE + 0x1000, GICD_SIZE,
	    GICR_BASE, GICR_SIZE), EINVAL, "unaligned distributor");
	expect(attach(ctx, VM_VGIC_V3, GICD_BASE, GICD_SIZE, GICR_BASE, 0),
	    EINVAL, "no redistributor");
	expect(attach(ctx, VM_VGIC_V3, GICD_BASE, GICD_SIZE, GICR_BASE,
	    0x30000), EINVAL, "partial redistributor frame");
	expect(attach(ctx, VM_VGIC_V3, GICD_BASE, GICD_SIZE, GICR_BASE,
	    (VM_MAXCPU + 1) * GICR_SIZE), EINVAL, "more frames than vCPUs");
	expect(attach(ctx, VM_VGIC_V3, GICR_BASE + 0x10000, GICD_SIZE,
	    GICR_BASE, GICR_SIZE), EINVAL, "overlapping regions");
	expect(attach(ctx, VM_VGIC_V3, IPA_SIZE, GICD_SIZE, GICR_BASE,
	    GICR_SIZE), EINVAL, "distributor past the IPA space");
	expect(attach(ctx, VM_VGIC_V3, GICD_BASE, GICD_SIZE,
	    IPA_SIZE - 0x10000, GICR_SIZE), EINVAL,
	    "redistributor crossing the IPA limit");
	expect(attach(ctx, VM_VGIC_V3, GICD_BASE, GICD_SIZE,
	    (uint64_t)-0x10000, GICR_SIZE), EINVAL,
	    "redistributor wrapping");
	expect(attach(ctx, VM_VGIC_V3, GICD_BASE, GICD_SIZE, GICR_BASE,
	    GICR_SIZE), 0, "attach");
	expect(attach(ctx, VM_VGIC_V3, GICD_BASE, GICD_SIZE, GICR_BASE,
	    GICR_SIZE), EEXIST, "second attach");

	for (uint_t i = 0; i < ARRAY_SIZE(bad_irqs); i++) {
		char what[32];

		(void) snprintf(what, sizeof (what), "assert %u", bad_irqs[i]);
		expect(vm_assert_irq(ctx, bad_irqs[i]), EINVAL, what);
		expect(vm_pulse_irq(ctx, bad_irqs[i]), EINVAL, "pulse");
	}
	expect(vm_assert_irq(ctx, 32), 0, "assert 32");
	expect(vm_deassert_irq(ctx, 32), 0, "deassert 32");
	expect(vm_assert_irq(ctx, 1019), 0, "assert 1019");
	expect(vm_deassert_irq(ctx, 1019), 0, "deassert 1019");
	expect(vm_raise_msi(ctx, GICD_BASE + 0x40, 40), 0, "MSI 40");
	expect(vm_raise_msi(ctx, GICD_BASE + 0x40, 31), EINVAL, "MSI 31");
	expect(vm_raise_msi(ctx, GICD_BASE + 0x40, 1020), EINVAL,
	    "MSI 1020");
	expect(vm_raise_msi(ctx, GICD_BASE, 40), EINVAL,
	    "MSI to another address");

	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");

	imm = test_run_to_hvc(vcpu, &ventry, &vexit);
	test_check_exception(vcpu, &vexit, imm, &ldp_case);
	for (;;) {
		while (test_run_vcpu(vcpu, &ventry, &vexit) == VEK_REENTR)
			;
		if (vexit_match_mmio(&vexit, true, GICR_BASE + GICR_SIZE, 4,
		    NULL)) {
			ventry_fulfill_mmio(&vexit, &ventry, 0xabc);
			continue;
		}
		if (vexit.exitcode == VM_EXITCODE_HVC &&
		    (vexit.u.hyp.esr & 0xffff) == 1)
			break;
		test_fail_vmexit(&vexit);
	}

	for (uint_t i = 0; i < ARRAY_SIZE(res); i++) {
		const uint64_t v = test_get_reg(vcpu, res[i].reg);

		(void) printf("%s: %lx\n", res[i].name, v);
		if (v != res[i].want)
			test_fail_msg("%s: expected %lx\n", res[i].name,
			    res[i].want);
	}
	test_pass();
}
