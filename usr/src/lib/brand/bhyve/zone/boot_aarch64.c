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

/*
 * The arm64 machine for the bhyve brand.  bhyve's arm64 machine has no LPC
 * bus, SMBIOS, ACPI tables, framebuffer, AHCI, NVMe or PCI passthrough: its
 * firmware is a bootrom (edk2 or U-Boot) and its console the one pl011 UART,
 * which edk2 needs.  A zone configuration that asks for any of those is
 * refused here rather than handed to bhyve.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/param.h>
#include <unistd.h>

#include "boot.h"

#define	UEFI_BOOTROM		"/usr/share/bhyve/uefi-rom.bin"
#define	UBOOT_BOOTROM		"/usr/share/bhyve/uboot-rom.bin"

/*
 * Values bhyve parses as a comma-separated option list must not carry a comma
 * of their own, or they would add options to the device.
 */
static int
check_no_comma(const char *what, const char *name, const char *val)
{
	if (strchr(val, ',') != NULL) {
		(void) printf("Error: %s %s: '%s' contains a comma\n",
		    what, name, val);
		return (-1);
	}
	return (0);
}

/* A sector size for bhyve's sectorsize option: N or N/N. */
static boolean_t
is_sector_size(const char *val)
{
	size_t n = strspn(val, "0123456789");

	if (n == 0)
		return (B_FALSE);
	if (val[n] == '\0')
		return (B_TRUE);
	if (val[n] != '/')
		return (B_FALSE);
	val += n + 1;
	n = strspn(val, "0123456789");
	return (n != 0 && val[n] == '\0');
}

static int
check_devices(void)
{
	char *devices, *dev, *lasts;
	int ret = 0;

	if ((devices = get_zcfg_var("device", "resources", NULL)) == NULL)
		return (0);
	/* add_devices() tokenizes the variable itself later. */
	if ((devices = strdup(devices)) == NULL) {
		(void) printf("Error: strdup failed\n");
		return (-1);
	}

	for (dev = strtok_r(devices, " ", &lasts); dev != NULL && ret == 0;
	    dev = strtok_r(NULL, " ", &lasts)) {
		const char *model, *path, *bsz;

		if (dev[0] == '\0')
			continue;
		model = get_zcfg_var("device", dev, "model");
		path = get_zcfg_var("device", dev, "path");
		bsz = get_zcfg_var("device", dev, "guest_block_size");
		if (model != NULL && strcmp(model, "virtio") != 0) {
			(void) printf("Error: device %s: model '%s' is not "
			    "available on arm64; use virtio\n", dev, model);
			ret = -1;
		} else if (path != NULL &&
		    check_no_comma("device", dev, path) != 0) {
			ret = -1;
		} else if (bsz != NULL && !is_sector_size(bsz)) {
			(void) printf("Error: device %s: guest_block_size '%s' "
			    "is not a number\n", dev, bsz);
			ret = -1;
		}
	}
	free(devices);
	return (ret);
}

static int
check_nets(void)
{
	char *nets, *net, *lasts;
	int ret = 0;

	if ((nets = get_zcfg_var("net", "resources", NULL)) == NULL)
		return (0);
	if ((nets = strdup(nets)) == NULL) {
		(void) printf("Error: strdup failed\n");
		return (-1);
	}
	for (net = strtok_r(nets, " ", &lasts); net != NULL && ret == 0;
	    net = strtok_r(NULL, " ", &lasts)) {
		if (net[0] != '\0')
			ret = check_no_comma("net", net, net);
	}
	free(nets);
	return (ret);
}

/*
 * Refuse x86-only parts of the configuration.  A VNC port is ignored with a
 * warning: there is no framebuffer to attach it to.
 */
int
arm64_check_config(void)
{
	const char *val;

	if (get_zcfg_var("attr", "com2", NULL) != NULL) {
		(void) printf("Error: attr com2: arm64 guests have one serial "
		    "port, com1\n");
		return (-1);
	}
	if ((val = get_zcfg_var("attr", "bootrom", NULL)) != NULL &&
	    strcmp(val, "bios") == 0) {
		(void) printf("Error: attr bootrom: 'bios' (UEFI with CSM) is "
		    "x86 only\n");
		return (-1);
	}
	/* getenv() directly: get_zcfg_var() would log the password. */
	if (((val = get_zcfg_var("attr", "vnc_port", NULL)) != NULL &&
	    strcmp(val, "-1") != 0) ||
	    getenv("_ZONECFG_attr_vnc_password") != NULL) {
		(void) printf("Warning: VNC settings ignored: arm64 guests "
		    "have no framebuffer\n");
	}
	return (check_devices() != 0 || check_nets() != 0 ? -1 : 0);
}

static int
add_opt(int *argc, char **argv, const char *var, const char *val)
{
	char opt[MAXPATHLEN];

	if (snprintf(opt, sizeof (opt), "%s=%s", var, val) >= sizeof (opt)) {
		(void) printf("Error: value of %s too long\n", var);
		return (-1);
	}
	if (add_arg(argc, argv, "-o") != 0 || add_arg(argc, argv, opt) != 0)
		return (-1);
	return (0);
}

/*
 * A bootrom path names a file in the zone root, where bhyve opens it, so it
 * must not climb out with "..".
 */
static boolean_t
path_has_dotdot(const char *path)
{
	size_t len = strlen(path);

	return (strcmp(path, "..") == 0 || strncmp(path, "../", 3) == 0 ||
	    strstr(path, "/../") != NULL ||
	    (len >= 3 && strcmp(path + len - 3, "/..") == 0));
}

/*
 * The UUID, the bootrom and the console.  "uefi", the default, names edk2;
 * "uboot" names U-Boot, whose EFI loader also starts the EFI programs a UEFI
 * guest disk holds.
 */
int
arm64_add_machine(int *argc, char **argv)
{
	const char *uuid = getenv("_ZONECFG_uuid");
	const char *rom = get_zcfg_var("attr", "bootrom", NULL);
	const char *con = get_zcfg_var("attr", "com1", NULL);
	boolean_t packaged = B_FALSE;

	if (uuid != NULL &&
	    (add_arg(argc, argv, "-U") != 0 || add_arg(argc, argv, uuid) != 0))
		return (-1);

	if (rom == NULL || strcmp(rom, "uefi") == 0) {
		rom = UEFI_BOOTROM;
		packaged = B_TRUE;
	} else if (strcmp(rom, "uboot") == 0) {
		rom = UBOOT_BOOTROM;
		packaged = B_TRUE;
	} else if (rom[0] != '/' || path_has_dotdot(rom)) {
		(void) printf("Error: attr bootrom: '%s' is not 'uefi', "
		    "'uboot' or an absolute path without '..'\n", rom);
		return (-1);
	}
	/*
	 * The zone's /usr is the global zone's, so a missing packaged ROM shows
	 * here.  Any other path is left for bhyve to open in the zone.
	 */
	if (packaged && access(rom, R_OK) != 0) {
		(void) printf("Error: attr bootrom: '%s' not found\n", rom);
		return (-1);
	}
	if (add_opt(argc, argv, "bootrom", rom) != 0)
		return (-1);

	if (con != NULL && add_opt(argc, argv, "console", con) != 0)
		return (-1);
	return (0);
}
