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
 * Host side of the multi-vCPU tests: every vCPU of the VM runs in its own
 * thread until the VM suspends.  vCPU 0 starts at the payload's entry and the
 * kernel holds the others until the guest starts them with PSCI CPU_ON.
 */

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <sys/types.h>
#include <sys/processor.h>
#include <sys/procset.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"
#include "payload_smp.h"
#include "payload_vgic.h"
#include "smp_common.h"

typedef struct smp_arg {
	smp_vm_t	*sa_vm;
	uint_t		sa_id;
} smp_arg_t;

static void *
smp_thread(void *arg)
{
	smp_arg_t *sa = arg;
	smp_vm_t *sv = sa->sa_vm;
	const uint_t id = sa->sa_id;
	struct vcpu *vcpu = sv->sv_vcpu[id];
	struct vm_entry ventry;
	struct vm_exit vexit;

	free(sa);
	bzero(&ventry, sizeof (ventry));
	if (sv->sv_bind != NULL &&
	    processor_bind(P_LWPID, P_MYID, sv->sv_bind[id], NULL) != 0)
		test_fail_errno(errno, "Could not bind a vCPU thread");

	for (;;) {
		if (vm_run(vcpu, &ventry, &vexit) != 0) {
			if (sv->sv_quiet)
				return (NULL);
			test_fail_errno(errno, "Failure during vcpu entry");
		}
		ventry.cmd = VEC_DEFAULT;
		switch (vexit.exitcode) {
		case VM_EXITCODE_BOGUS:
			continue;
		case VM_EXITCODE_SUSPENDED:
			sv->sv_how[id] = vexit.u.suspended.how;
			return (NULL);
		default:
			if (sv->sv_quiet)
				return (NULL);
			(void) fprintf(stderr, "vcpu %u:\n", id);
			test_fail_vmexit(&vexit);
		}
	}
}

/*
 * Create ncpu vCPUs, attach a vGIC with a frame for each if vgic, and map the
 * data page.  The caller may set sv_quiet and sv_bind before smp_start().
 */
void
smp_setup(smp_vm_t *sv, struct vmctx *ctx, uint_t ncpu, bool vgic)
{
	int err;

	bzero(sv, sizeof (*sv));
	sv->sv_ctx = ctx;
	sv->sv_ncpu = ncpu;
	sv->sv_vcpu = calloc(ncpu, sizeof (struct vcpu *));
	sv->sv_tid = calloc(ncpu, sizeof (pthread_t));
	sv->sv_how = calloc(ncpu, sizeof (enum vm_suspend_how));
	if (sv->sv_vcpu == NULL || sv->sv_tid == NULL || sv->sv_how == NULL)
		test_fail_msg("out of memory\n");

	if (vgic)
		test_attach_vgic_n(ctx, ncpu);
	for (uint_t i = 0; i < ncpu; i++) {
		if ((sv->sv_vcpu[i] = vm_vcpu_open(ctx, (int)i)) == NULL)
			test_fail_errno(errno, "Could not open a vcpu");
		if ((err = test_setup_vcpu(sv->sv_vcpu[i],
		    MEM_LOC_PAYLOAD)) != 0)
			test_fail_errno(err, "Could not initialize a vcpu");
	}
	sv->sv_ctl = vm_map_gpa(ctx, SMP_CTL, MEM_LOC_RAM + MEM_SIZE_RAM -
	    SMP_CTL);
	if (sv->sv_ctl == NULL)
		test_fail_msg("Could not map the data page\n");
}

void
smp_start(smp_vm_t *sv)
{
	for (uint_t i = 0; i < sv->sv_ncpu; i++) {
		smp_arg_t *sa = malloc(sizeof (*sa));
		int err;

		if (sa == NULL)
			test_fail_msg("out of memory\n");
		sa->sa_vm = sv;
		sa->sa_id = i;
		err = pthread_create(&sv->sv_tid[i], NULL, smp_thread, sa);
		if (err != 0)
			test_fail_errno(err, "Could not start a vCPU thread");
	}
}

void
smp_join(smp_vm_t *sv)
{
	for (uint_t i = 0; i < sv->sv_ncpu; i++)
		(void) pthread_join(sv->sv_tid[i], NULL);
}

/* Every vCPU saw the power-off, and the guest reported no failure. */
void
smp_check_off(const smp_vm_t *sv)
{
	if (sv->sv_ctl[CTL_FAIL] != 0) {
		test_fail_msg("guest failure %lu, value 0x%lx\n",
		    sv->sv_ctl[CTL_FAIL], sv->sv_ctl[CTL_FAILVAL]);
	}
	for (uint_t i = 0; i < sv->sv_ncpu; i++) {
		if (sv->sv_how[i] != VM_SUSPEND_POWEROFF) {
			test_fail_msg("vcpu %u ended with suspend %d\n", i,
			    sv->sv_how[i]);
		}
	}
}

volatile uint64_t *
smp_slot(const smp_vm_t *sv, uint_t id)
{
	return (&sv->sv_ctl[(SMP_SLOTS - SMP_CTL) / 8 +
	    ((uint64_t)id << SMP_SLOT_SHIFT) / 8]);
}

/* Up to max online host CPUs, in order of ID.  Returns how many. */
uint_t
smp_host_cpus(processorid_t *cpus, uint_t max)
{
	const long top = sysconf(_SC_CPUID_MAX);
	uint_t n = 0;

	for (processorid_t c = 0; c <= top && n < max; c++) {
		if (p_online(c, P_STATUS) == P_ONLINE)
			cpus[n++] = c;
	}
	return (n);
}
