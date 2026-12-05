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

#ifndef _LINUX_BOOT_H_
#define	_LINUX_BOOT_H_

#include <sys/types.h>

struct vmctx;

struct linux_boot {
	uint64_t	lb_entry;	/* kernel entry point */
	uint64_t	lb_fdt;		/* where the device tree goes */
	uint64_t	lb_initrd_start;
	uint64_t	lb_initrd_end;	/* equal to start without an initrd */
};

int	linux_boot_load(struct vmctx *, const char *, const char *, size_t,
	    struct linux_boot *);

#endif	/* _LINUX_BOOT_H_ */
