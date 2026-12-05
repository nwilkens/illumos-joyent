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

#ifndef _COMPAT_FREEBSD_AARCH64_MACHINE_ATOMIC_H_
#define	_COMPAT_FREEBSD_AARCH64_MACHINE_ATOMIC_H_

/*
 * The FreeBSD atomic(9) operations bhyve uses, on the compiler's atomic
 * builtins.  Unlike x86, arm64 reorders plain loads and stores, so the
 * acquire, release and fence forms must emit barriers.
 */

static __inline u_int
atomic_load_acq_short(volatile u_short *p)
{
	return (__atomic_load_n(p, __ATOMIC_ACQUIRE));
}

static __inline u_int
atomic_load_acq_int(volatile u_int *p)
{
	return (__atomic_load_n(p, __ATOMIC_ACQUIRE));
}

static __inline u_long
atomic_load_acq_long(volatile u_long *p)
{
	return (__atomic_load_n(p, __ATOMIC_ACQUIRE));
}

static __inline void
atomic_store_rel_int(volatile u_int *p, u_int v)
{
	__atomic_store_n(p, v, __ATOMIC_RELEASE);
}

static __inline void
atomic_store_rel_long(volatile u_long *p, u_long v)
{
	__atomic_store_n(p, v, __ATOMIC_RELEASE);
}

static __inline int
atomic_cmpset_int(volatile u_int *dst, u_int expect, u_int src)
{
	return (__atomic_compare_exchange_n(dst, &expect, src, 0,
	    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
}

static __inline int
atomic_cmpset_long(volatile u_long *dst, u_long expect, u_long src)
{
	return (__atomic_compare_exchange_n(dst, &expect, src, 0,
	    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
}

static __inline int
atomic_testandset_int(volatile u_int *p, u_int v)
{
	const u_int bit = 1U << (v & 0x1f);

	return ((__atomic_fetch_or(p, bit, __ATOMIC_SEQ_CST) & bit) != 0);
}

static __inline u_int
atomic_fetchadd_int(volatile u_int *p, u_int v)
{
	return (__atomic_fetch_add(p, v, __ATOMIC_SEQ_CST));
}

static __inline void
atomic_set_int(volatile u_int *p, u_int v)
{
	(void) __atomic_fetch_or(p, v, __ATOMIC_SEQ_CST);
}

static __inline void
atomic_clear_int(volatile u_int *p, u_int v)
{
	(void) __atomic_fetch_and(p, ~v, __ATOMIC_SEQ_CST);
}

static __inline void
atomic_subtract_int(volatile u_int *p, u_int v)
{
	(void) __atomic_fetch_sub(p, v, __ATOMIC_SEQ_CST);
}

static __inline void
atomic_set_long(volatile u_long *p, u_long v)
{
	(void) __atomic_fetch_or(p, v, __ATOMIC_SEQ_CST);
}

static __inline void
atomic_clear_long(volatile u_long *p, u_long v)
{
	(void) __atomic_fetch_and(p, ~v, __ATOMIC_SEQ_CST);
}

static __inline u_int
atomic_swap_int(volatile u_int *p, u_int v)
{
	return (__atomic_exchange_n(p, v, __ATOMIC_SEQ_CST));
}

static __inline u_long
atomic_swap_long(volatile u_long *p, u_long v)
{
	return (__atomic_exchange_n(p, v, __ATOMIC_SEQ_CST));
}

#define	atomic_store_short(p, v)	\
	    (*(volatile u_short *)(p) = (u_short)(v))
#define	atomic_store_int(p, v)		\
	    (*(volatile u_int *)(p) = (u_int)(v))

#define	atomic_load_32(p)  (*(volatile uint32_t *)(p))
#define	atomic_load_64(p)  (*(volatile uint64_t *)(p))

#define	atomic_readandclear_int(p)	atomic_swap_int(p, 0)
#define	atomic_readandclear_long(p)	atomic_swap_long(p, 0)

/* Operations on 32-bit double words. */
#define	atomic_load_acq_32	atomic_load_acq_int
#define	atomic_store_rel_32	atomic_store_rel_int
#define	atomic_cmpset_32	atomic_cmpset_int

/* Operations on 64-bit quad words. */
#define	atomic_cmpset_64	atomic_cmpset_long
#define	atomic_readandclear_64	atomic_readandclear_long

/* Operations on pointers. */
#define	atomic_cmpset_ptr	atomic_cmpset_long

/* Needed for the membar functions */
#include_next <sys/atomic.h>

static __inline void
atomic_thread_fence_acq(void)
{
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
}

static __inline void
atomic_thread_fence_rel(void)
{
	__atomic_thread_fence(__ATOMIC_RELEASE);
}

static __inline void
atomic_thread_fence_seq_cst(void)
{
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
}

#define	mb()			membar_enter()
#define	rmb()			membar_consumer()
#define	wmb()			membar_producer()

#endif	/* _COMPAT_FREEBSD_AARCH64_MACHINE_ATOMIC_H_ */
