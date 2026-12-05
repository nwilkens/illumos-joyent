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
#include <strings.h>
#include <unistd.h>

#include <sys/types.h>
#include <sys/processor.h>
#include <sys/procset.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"

#define	NREGS		28
#define	FIELD(v, s)	(((v) >> (s)) & 0xf)

static const char *regnames[NREGS] = {
	"MIDR", "MPIDR", "REVIDR", "PFR0", "PFR1", "PFR2", "ZFR0", "SMFR0",
	"DFR0", "DFR1", "AFR0", "ISAR0", "ISAR1", "ISAR2", "ISAR3", "MMFR0",
	"MMFR1", "MMFR2", "MMFR3", "MMFR4", "ID_PFR0", "MVFR0", "CTR", "CLIDR",
	"AIDR", "CCSIDR(L1D)", "CCSIDR(L2)", "DCZID"
};

typedef struct field_check {
	uint_t		fc_reg;
	uint_t		fc_shift;
	uint_t		fc_val;
	const char	*fc_name;
} field_check_t;

/* Features the guest must not see, and the debug features it is offered */
static const field_check_t checks[] = {
	{ 3, 32, 0, "SVE" },
	{ 3, 40, 0, "MPAM" },
	{ 3, 44, 0, "AMU" },
	{ 3, 28, 0, "RAS" },
	{ 3, 36, 0, "SEL2" },
	{ 4, 8, 0, "MTE" },
	{ 4, 16, 0, "MPAM_frac" },
	{ 4, 24, 0, "SME" },
	{ 4, 28, 0, "RNDR_trap" },
	{ 4, 36, 0, "NMI" },
	{ 8, 0, 6, "DebugVer" },
	{ 8, 4, 0, "TraceVer" },
	{ 8, 8, 0, "PMUVer" },
	{ 8, 12, 1, "BRPs" },
	{ 8, 20, 1, "WRPs" },
	{ 8, 32, 0, "PMSVer" },
	{ 8, 40, 0, "TraceFilt" },
	{ 8, 44, 0, "TraceBuffer" },
	{ 8, 52, 0, "BRBE" },
	{ 12, 4, 0, "APA" },
	{ 12, 8, 0, "API" },
	{ 12, 24, 0, "GPA" },
	{ 12, 28, 0, "GPI" },
	{ 12, 60, 0, "LS64" },
	{ 15, 60, 0, "ECV" },
	{ 15, 56, 0, "FGT" },
	{ 16, 8, 0, "VH" },
	{ 17, 24, 0, "NV" },
};

static void
read_regs(struct vcpu *vcpu, uint64_t *r)
{
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };

	if (vm_set_register(vcpu, VM_REG_GUEST_PC, MEM_LOC_PAYLOAD) != 0)
		test_fail_errno(errno, "Could not set pc");
	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 1)
		test_fail_vmexit(&vexit);
	for (uint_t i = 0; i < NREGS; i++)
		r[i] = test_get_reg(vcpu, VM_REG_GUEST_X0 + i);
}

/*
 * The guest's ID registers must be the same whichever CPU the vCPU runs on,
 * so a guest never sees a feature only some cores have, and they must hide
 * what the vmm does not virtualize.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vmctx *ctx;
	struct vcpu *vcpu;
	uint64_t first[NREGS], r[NREGS];
	long maxid;
	int err, ncpus = 0, first_cpu = -1;

	test_timeout(120);
	ctx = test_initialize(test_suite_name);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");

	maxid = sysconf(_SC_CPUID_MAX);
	for (processorid_t c = 0; c <= maxid; c++) {
		if (p_online(c, P_STATUS) != P_ONLINE)
			continue;
		if (processor_bind(P_LWPID, P_MYID, c, NULL) != 0)
			test_fail_errno(errno, "Could not bind");
		read_regs(vcpu, r);
		ncpus++;
		if (first_cpu < 0) {
			first_cpu = c;
			bcopy(r, first, sizeof (first));
			for (uint_t i = 0; i < NREGS; i++) {
				(void) printf("%-12s %016lx\n", regnames[i],
				    r[i]);
			}
			continue;
		}
		for (uint_t i = 0; i < NREGS; i++) {
			if (r[i] != first[i]) {
				test_fail_msg("%s is %lx on cpu %d, %lx on "
				    "cpu %d\n", regnames[i], r[i], c, first[i],
				    first_cpu);
			}
		}
	}
	(void) processor_bind(P_LWPID, P_MYID, PBIND_NONE, NULL);
	(void) printf("identical on %d CPUs\n", ncpus);

	for (uint_t i = 0; i < sizeof (checks) / sizeof (checks[0]); i++) {
		const field_check_t *fc = &checks[i];
		uint64_t v = FIELD(first[fc->fc_reg], fc->fc_shift);

		if (v != fc->fc_val) {
			test_fail_msg("%s.%s is %lx, expected %x\n",
			    regnames[fc->fc_reg], fc->fc_name, v, fc->fc_val);
		}
	}
	if (first[6] != 0 || first[7] != 0 || first[9] != 0 ||
	    first[10] != 0 || first[20] != 0 || first[21] != 0)
		test_fail_msg("an ID register for a hidden feature is set\n");
	if (FIELD(first[15], 0) > 2)
		test_fail_msg("PARange exceeds 40 bits\n");
	test_pass();
}
