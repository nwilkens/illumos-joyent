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

#ifndef _SYS_HYP_CAPS_H
#define	_SYS_HYP_CAPS_H

/*
 * Hypervisor properties of the system, valid once all CPUs have started.
 * Each value is the most every CPU supports.
 */

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _KERNEL

struct cpu;

extern void hyp_cpu_init(struct cpu *);
extern void hyp_caps_init(void);

extern boolean_t hyp_vhe_all_cpus(void);
extern uint_t hyp_pa_bits(void);
extern uint_t hyp_vmid_bits(void);
extern uint_t hyp_ich_lrs(void);
extern uint_t hyp_ich_pri_bits(void);
extern uint_t hyp_ich_pre_bits(void);
extern uint_t hyp_ich_id_bits(void);
extern uint32_t hyp_ich_vtr_flags(void);

#endif /* _KERNEL */

#ifdef __cplusplus
}
#endif

#endif /* _SYS_HYP_CAPS_H */
