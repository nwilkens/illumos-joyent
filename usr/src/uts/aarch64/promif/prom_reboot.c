/*
 * CDDL HEADER START
 *
 * The contents of this file are subject to the terms of the
 * Common Development and Distribution License, Version 1.0 only
 * (the "License").  You may not use this file except in compliance
 * with the License.
 *
 * You can obtain a copy of the license at usr/src/OPENSOLARIS.LICENSE
 * or http://www.opensolaris.org/os/licensing.
 * See the License for the specific language governing permissions
 * and limitations under the License.
 *
 * When distributing Covered Code, include this CDDL HEADER in each
 * file and include the License file at usr/src/OPENSOLARIS.LICENSE.
 * If applicable, add the following below this CDDL HEADER, with the
 * fields enclosed by brackets "[]" replaced with your own identifying
 * information: Portions Copyright [yyyy] [name of copyright owner]
 *
 * CDDL HEADER END
 */
/*
 * Copyright 2004 Sun Microsystems, Inc.  All rights reserved.
 * Use is subject to license terms.
 * Copyright 2026 Edgecast Cloud LLC.
 */


#include <sys/promif.h>
#include <sys/promimpl.h>
#include <sys/bootsvcs.h>
#include <sys/sunddi.h>

/*
 * Seconds to wait for a key at the reboot prompt before resetting.  When it
 * is 0, the prompt waits until a key arrives, and a panic resets without
 * showing it.  Set with the prom_reset_wait boot property.
 */
uint_t prom_reset_wait = 60;

void
prom_wait_key(uint_t secs)
{
	for (uint64_t i = 0; secs == 0 || i < (uint64_t)secs * 100; i++) {
		if (BSVC_ISCHAR(SYSP) != 0) {
			(void) BSVC_GETCHAR(SYSP);
			return;
		}
		drv_usecwait(10000);
	}
}

void
prom_reboot_prompt(void)
{
	if (prom_reset_wait != 0) {
		prom_printf("Press any key to reboot, or wait %u seconds.\n",
		    prom_reset_wait);
	} else {
		prom_printf("Press any key to reboot.\n");
	}
	prom_wait_key(prom_reset_wait);
	prom_printf("Resetting...\n");
}

/*ARGSUSED*/
void
prom_reboot(char *bootstr)
{
	BSVC_RESET(SYSP, false);
}

void
prom_power_off(void)
{
	BSVC_RESET(SYSP, true);
}

