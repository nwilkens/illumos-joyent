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

#ifndef _COMPAT_FREEBSD_AARCH64_MACHINE_CPUFUNC_H_
#define	_COMPAT_FREEBSD_AARCH64_MACHINE_CPUFUNC_H_

#include <sys/types.h>

static __inline int
ffsl(long mask)
{
	return (__builtin_ffsl(mask));
}

static __inline int
fls(int mask)
{
	return (mask == 0 ? 0 : 32 - __builtin_clz((u_int)mask));
}

static __inline int
flsl(long mask)
{
	return (mask == 0 ? 0 : 64 - __builtin_clzl((u_long)mask));
}

static __inline int
flsll(long long mask)
{
	return (flsl((long)mask));
}

#endif	/* _COMPAT_FREEBSD_AARCH64_MACHINE_CPUFUNC_H_ */
