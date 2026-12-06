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
 * Check that a process in a non-global zone reaches only its own VMs and
 * datalinks through vmm and viona.  The parent, in the global zone, creates a
 * VM and looks up two links.  A child opens /dev/viona, enters the zone, and
 * then must see only the zone's own VM in /dev/vmm, must not be able to open
 * or destroy the global zone's VM or attach viona to the link outside the
 * zone, and must be able to attach viona to the zone's link and VM.
 *
 * Usage: viona_zone zone link-in-zone link-outside-zone
 *
 * The zone must be a running bhyve zone, whose VM is the only one it may
 * have, and link-in-zone must be assigned to it and not used by its VM, for
 * example by dladm set-linkprop -t -p zone=.
 */

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <zone.h>
#include <dirent.h>
#include <libdladm.h>
#include <libdllink.h>

#include <sys/ccompile.h>
#include <sys/param.h>
#include <sys/wait.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <sys/viona_io.h>
#include <vmmapi.h>

static const char *test_name = "viona_zone";
static uint_t failures;

static void __NORETURN
fatal(const char *fmt, ...)
{
	va_list ap;

	(void) printf("FAIL %s: ", test_name);
	va_start(ap, fmt);
	(void) vprintf(fmt, ap);
	va_end(ap);
	(void) printf("\n");
	exit(EXIT_FAILURE);
}

static void
check(bool ok, const char *what, int err)
{
	(void) printf("%s %s (errno %d)\n", ok ? "ok  " : "FAIL", what, err);
	if (!ok)
		failures++;
}

static datalink_id_t
linkid(const char *name)
{
	dladm_handle_t dh;
	datalink_id_t id;

	if (dladm_open(&dh) != DLADM_STATUS_OK)
		fatal("dladm_open");
	if (dladm_name2info(dh, name, &id, NULL, NULL, NULL) !=
	    DLADM_STATUS_OK)
		fatal("no datalink %s", name);
	dladm_close(dh);
	return (id);
}

static int
viona_create(int vfd, datalink_id_t id, int vmfd)
{
	vioc_create_t vc = { .c_linkid = id, .c_vmfd = vmfd };

	return (ioctl(vfd, VNA_IOC_CREATE, &vc) == 0 ? 0 : errno);
}

/* Runs in the zone; returns the number of failed checks. */
static uint_t
in_zone(const char *gzvm, int vfd, datalink_id_t inside,
    datalink_id_t outside)
{
	struct vm_destroy_req dr = { 0 };
	struct dirent *de;
	char zvm[VM_MAX_NAMELEN] = "";
	uint_t nvm = 0;
	DIR *dir;
	int ctlfd, vmfd, err;

	/* The zone sees its own VM and not the global zone's. */
	if ((dir = opendir("/dev/vmm")) == NULL)
		fatal("opendir /dev/vmm in the zone: %s", strerror(errno));
	while ((de = readdir(dir)) != NULL) {
		if (de->d_name[0] == '.')
			continue;
		check(strcmp(de->d_name, gzvm) != 0,
		    "global zone's VM hidden in /dev/vmm", 0);
		(void) strlcpy(zvm, de->d_name, sizeof (zvm));
		nvm++;
	}
	(void) closedir(dir);
	check(nvm == 1, "one VM listed in the zone's /dev/vmm", (int)nvm);
	if (nvm != 1)
		return (failures);

	char path[MAXPATHLEN];
	(void) snprintf(path, sizeof (path), "/dev/vmm/%s", gzvm);
	vmfd = open(path, O_RDWR);
	err = vmfd < 0 ? errno : 0;
	check(vmfd < 0 && err == ENOENT, "open the global zone's VM", err);

	if ((ctlfd = open(VMM_CTL_DEV, O_RDWR)) < 0)
		fatal("open %s in the zone: %s", VMM_CTL_DEV, strerror(errno));
	(void) strlcpy(dr.name, gzvm, sizeof (dr.name));
	err = ioctl(ctlfd, VMM_DESTROY_VM, &dr) == 0 ? 0 : errno;
	check(err == EPERM, "destroy the global zone's VM", err);
	(void) close(ctlfd);

	(void) snprintf(path, sizeof (path), "/dev/vmm/%s", zvm);
	if ((vmfd = open(path, O_RDWR)) < 0)
		fatal("open %s: %s", path, strerror(errno));

	err = viona_create(vfd, outside, vmfd);
	check(err == ENOENT, "viona on a link outside the zone", err);

	err = viona_create(vfd, inside, vmfd);
	check(err == 0, "viona on the zone's link", err);
	if (err == 0 && ioctl(vfd, VNA_IOC_DELETE, 0) != 0)
		check(false, "delete the zone's viona link", errno);

	(void) close(vmfd);
	return (failures);
}

int
main(int argc, char *argv[])
{
	char gzvm[VM_MAX_NAMELEN];
	datalink_id_t inside, outside;
	struct vmctx *ctx;
	zoneid_t zid;
	pid_t pid;
	int status;

	if (argc != 4)
		fatal("usage: %s zone link-in-zone link-outside-zone", argv[0]);
	if ((zid = getzoneidbyname(argv[1])) < 0)
		fatal("no running zone %s", argv[1]);
	if (zid == GLOBAL_ZONEID || getzoneid() != GLOBAL_ZONEID)
		fatal("run in the global zone against another zone");
	inside = linkid(argv[2]);
	outside = linkid(argv[3]);

	(void) snprintf(gzvm, sizeof (gzvm), "bhyve-test-%s-gz-%d", test_name,
	    getpid());
	if (vm_create(gzvm, 0) != 0)
		fatal("vm_create: %s", strerror(errno));
	if ((ctx = vm_open(gzvm)) == NULL)
		fatal("vm_open: %s", strerror(errno));

	(void) fflush(stdout);
	if ((pid = fork()) == -1)
		fatal("fork: %s", strerror(errno));
	if (pid == 0) {
		int vfd = open("/dev/viona", O_RDWR);

		if (vfd < 0)
			fatal("open /dev/viona: %s", strerror(errno));
		if (zone_enter(zid) != 0)
			fatal("zone_enter: %s", strerror(errno));
		_exit(in_zone(gzvm, vfd, inside, outside) == 0 ?
		    EXIT_SUCCESS : EXIT_FAILURE);
	}
	if (waitpid(pid, &status, 0) != pid)
		fatal("waitpid: %s", strerror(errno));
	vm_destroy(ctx);

	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		fatal("checks in zone %s failed", argv[1]);
	(void) printf("PASS %s\n", test_name);
	return (EXIT_SUCCESS);
}
