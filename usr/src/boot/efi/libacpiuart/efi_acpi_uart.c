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
 * Copyright 2025 Michael van der Westhuizen
 * Copyright 2026 Edgecast Cloud LLC.
 */

/*
 * Validate that the system is running with ACPI configuration tables.
 *
 * Once validated, initialise ACPICA and discover MMIO UARTs from ACPI.
 */

#include <efi.h>
#include <efilib.h>
#include <Guid/Acpi.h>
#include <Guid/SmBios.h>
#include <stdbool.h>
#include <smbios.h>

#include <acpi_efi.h>

extern void acpiuart_discover_uarts(bool);

/*
 * The DGX Spark's SPCR names a 16550 that is not its console.
 */
static bool
efi_spcr_uart_usable(void)
{
	caddr_t ptr;

	if ((ptr = efi_get_table(&gEfiSmbios3TableGuid)) == NULL)
		ptr = efi_get_table(&gEfiSmbiosTableGuid);
	smbios_locate(ptr);

	return (!smbios_match(NULL, "NVIDIA", "NVIDIA_DGX_Spark"));
}

void
acpiuart_ini(void)
{
	if (efi_get_table(&gEfiAcpi20TableGuid) == NULL)
		return;

	if (acpi_efi_init())
		acpiuart_discover_uarts(efi_spcr_uart_usable());

	acpi_efi_fini();
}
