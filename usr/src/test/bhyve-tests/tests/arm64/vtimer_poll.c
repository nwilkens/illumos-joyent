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

#include <libgen.h>

#include "in_guest.h"
#include "timer_common.h"

/*
 * The guest's virtual timer is the hardware timer, offset by CNTVOFF_EL2.  An
 * expired, unmasked timer must not stop the guest with an IRQ exit on every
 * entry, and the guest must see its own CTL value.
 */
int
main(int argc, char *argv[])
{
	timer_poll_main(basename(argv[0]));
}
