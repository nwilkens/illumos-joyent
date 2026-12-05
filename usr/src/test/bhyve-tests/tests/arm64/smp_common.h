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

#ifndef _SMP_COMMON_H_
#define	_SMP_COMMON_H_

#include <sys/types.h>
#include <sys/processor.h>
#include <pthread.h>
#include <stdbool.h>
#include <sys/vmm.h>

struct vmctx;
struct vcpu;

/* A VM whose vCPUs each run in a host thread (payload_smp.h). */
typedef struct smp_vm {
	struct vmctx		*sv_ctx;
	uint_t			sv_ncpu;
	bool			sv_quiet;	/* vm_run errors end a thread */
	processorid_t		*sv_bind;	/* host CPU per vCPU, or NULL */
	struct vcpu		**sv_vcpu;
	pthread_t		*sv_tid;
	enum vm_suspend_how	*sv_how;
	volatile uint64_t	*sv_ctl;	/* SMP_CTL in the guest */
} smp_vm_t;

void smp_setup(smp_vm_t *, struct vmctx *, uint_t, bool);
void smp_start(smp_vm_t *);
void smp_join(smp_vm_t *);
void smp_check_off(const smp_vm_t *);
volatile uint64_t *smp_slot(const smp_vm_t *, uint_t);
uint_t smp_host_cpus(processorid_t *, uint_t);

#endif /* _SMP_COMMON_H_ */
