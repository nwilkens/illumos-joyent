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

#ifndef _IN_GUEST_H_
#define	_IN_GUEST_H_

#include <sys/types.h>
#include <stdbool.h>
#include <sys/vmm.h>

#include "payload_common.h"

struct vmctx;
struct vcpu;

/* Payload bytes, linked in by the pobj_<test>.o object. */
extern uint8_t payload_data[];
extern uint32_t payload_size;

struct vmctx *test_initialize(const char *);
struct vmctx *test_create_vm(const char *);
void test_forget_vm(struct vmctx *);
void test_cleanup(bool);
void test_fail(void) __NORETURN;
void test_fail_errno(int, const char *) __NORETURN;
void test_fail_msg(const char *, ...) __NORETURN;
void test_fail_vmexit(const struct vm_exit *) __NORETURN;
void test_pass(void) __NORETURN;

int test_setup_vcpu(struct vcpu *, uint64_t);
uint64_t test_get_reg(struct vcpu *, int);

enum vm_exit_kind {
	/* Empty exit; the caller re-enters the guest. */
	VEK_REENTR,
	/* Anything else, for the test to handle. */
	VEK_UNHANDLED,
};

enum vm_exit_kind test_run_vcpu(struct vcpu *, struct vm_entry *,
    struct vm_exit *);

/* An exception the guest takes, as payload_vectors.h reports it */
typedef struct exc_expect {
	uint_t		ee_case;
	const char	*ee_name;
	uint16_t	ee_vec;		/* VEC_HVC_ value */
	uint32_t	ee_ec;
	uint32_t	ee_iss_mask;
	uint32_t	ee_iss;		/* ISS bits under ee_iss_mask */
	bool		ee_far;		/* FAR_EL1 must be ee_farval */
	uint64_t	ee_farval;
	uint_t		ee_elr_off;	/* ELR_EL1 minus the case's x19 */
	bool		ee_optional;	/* the case may complete instead */
} exc_expect_t;

void test_check_exception(struct vcpu *, const struct vm_exit *, uint16_t,
    const exc_expect_t *);
uint16_t test_run_to_hvc(struct vcpu *, struct vm_entry *, struct vm_exit *);
uint64_t test_get_stat(struct vcpu *, const char *);
void test_attach_vgic(struct vmctx *);
void test_attach_vgic_n(struct vmctx *, uint_t);
void test_timeout(uint_t);

void ventry_fulfill_mmio(const struct vm_exit *, struct vm_entry *, uint64_t);
bool vexit_match_mmio(const struct vm_exit *, bool, uint64_t, uint_t,
    uint64_t *);

#endif /* _IN_GUEST_H_ */
