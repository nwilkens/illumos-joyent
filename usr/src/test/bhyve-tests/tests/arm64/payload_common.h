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

#ifndef _PAYLOAD_COMMON_H_
#define	_PAYLOAD_COMMON_H_

/*
 * Guest RAM starts at 4 GiB.  The payload is linked to run there with the
 * MMU off (see Mapfile.payload); its data page follows the code.
 */
#define	MEM_LOC_RAM		0x100000000
#define	MEM_SIZE_RAM		0x10000
#define	MEM_LOC_PAYLOAD		MEM_LOC_RAM
#define	MEM_LOC_DATA		(MEM_LOC_RAM + 0x8000)

/* Device space with nothing mapped: accesses here are MMIO exits. */
#define	MMIO_TEST_ADDR		0x10000000

#endif /* _PAYLOAD_COMMON_H_ */
