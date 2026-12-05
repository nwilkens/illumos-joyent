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

#ifndef _COMPAT_FREEBSD_AARCH64_MACHINE_PARAM_H_
#define	_COMPAT_FREEBSD_AARCH64_MACHINE_PARAM_H_

#define	PAGE_SHIFT	12		/* LOG2(PAGE_SIZE) */
#define	PAGE_SIZE	(1<<PAGE_SHIFT)	/* bytes/page */
#define	PAGE_MASK	(PAGE_SIZE-1)

#define	PAGE_SIZE_64K	(1 << 16)

#endif	/* _COMPAT_FREEBSD_AARCH64_MACHINE_PARAM_H_ */
