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
 * VM, looks up two links and lends the first to the zone until the test ends.
 * A child opens /dev/viona, enters the zone, and then must see only the
 * zone's own VM in /dev/vmm, must not be able to open or destroy the global
 * zone's VM or attach viona to the link outside the zone, and must be able to
 * attach viona to the zone's link and VM.
 *
 * Usage: viona_zone zone spare-link outside-link
 *
 * The zone must be a running bhyve zone, whose VM is the only one it may
 * have.  Both links must be in the global zone and unused.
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
#include <libcontract.h>

#include <sys/ccompile.h>
#include <sys/param.h>
#include <sys/wait.h>
#include <sys/contract/process.h>
#include <sys/ctfs.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <sys/viona_io.h>
#include <vmmapi.h>

static const char *test_name = "viona_zone";
static uint_t failures;

/* What the parent must undo; the child leaves these alone. */
static pid_t parent;
static struct vmctx *gzctx;
static datalink_id_t lent = DATALINK_INVALID_LINKID;

static void lend_link(datalink_id_t, char *);

static void
cleanup(void)
{
	if (getpid() != parent)
		return;
	if (gzctx != NULL) {
		vm_destroy(gzctx);
		gzctx = NULL;
	}
	if (lent != DATALINK_INVALID_LINKID)
		lend_link(lent, NULL);
}

static void __NORETURN
fatal(const char *fmt, ...)
{
	va_list ap;

	(void) printf("FAIL %s: ", test_name);
	va_start(ap, fmt);
	(void) vprintf(fmt, ap);
	va_end(ap);
	(void) printf("\n");
	cleanup();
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

/* Assign link id to zone, or back to the global zone if zone is NULL. */
static void
lend_link(datalink_id_t id, char *zone)
{
	dladm_handle_t dh;
	dladm_status_t st;

	if (dladm_open(&dh) != DLADM_STATUS_OK)
		fatal("dladm_open");
	st = dladm_set_linkprop(dh, id, "zone", zone == NULL ? NULL : &zone,
	    zone == NULL ? 0 : 1, DLADM_OPT_ACTIVE);
	dladm_close(dh);
	if (st == DLADM_STATUS_OK)
		lent = zone == NULL ? DATALINK_INVALID_LINKID : id;
	else if (zone != NULL)
		fatal("set zone of link %u to %s: status %d", id, zone, st);
	else
		(void) printf("FAIL %s: cannot return link %u to the global "
		    "zone: status %d\n", test_name, id, st);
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

	if ((ctlfd = open(VMM_CTL_DEV, O_RDWR | O_EXCL)) < 0)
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
	zoneid_t zid;
	pid_t pid;
	int status, tmpl;

	if (argc != 4)
		fatal("usage: %s zone spare-link outside-link", argv[0]);
	if ((zid = getzoneidbyname(argv[1])) < 0)
		fatal("no running zone %s", argv[1]);
	if (zid == GLOBAL_ZONEID || getzoneid() != GLOBAL_ZONEID)
		fatal("run in the global zone against another zone");
	parent = getpid();
	inside = linkid(argv[2]);
	outside = linkid(argv[3]);
	lend_link(inside, argv[1]);

	(void) snprintf(gzvm, sizeof (gzvm), "bhyve-test-%s-gz-%d", test_name,
	    getpid());
	if (vm_create(gzvm, 0) != 0)
		fatal("vm_create: %s", strerror(errno));
	if ((gzctx = vm_open(gzvm)) == NULL) {
		struct vm_destroy_req dr = { 0 };
		int fd = open(VMM_CTL_DEV, O_RDWR | O_EXCL);

		(void) strlcpy(dr.name, gzvm, sizeof (dr.name));
		if (fd >= 0) {
			(void) ioctl(fd, VMM_DESTROY_VM, &dr);
			(void) close(fd);
		}
		fatal("vm_open: %s", strerror(errno));
	}

	/* zone_enter() needs the child alone in a new process contract. */
	if ((tmpl = open(CTFS_ROOT "/process/template", O_RDWR)) < 0)
		fatal("open process template: %s", strerror(errno));
	if (ct_pr_tmpl_set_param(tmpl, CT_PR_PGRPONLY) != 0 ||
	    ct_tmpl_set_critical(tmpl, 0) != 0 ||
	    ct_tmpl_set_informative(tmpl, 0) != 0 ||
	    ct_tmpl_activate(tmpl) != 0)
		fatal("process contract template: %s", strerror(errno));

	(void) fflush(stdout);
	if ((pid = fork()) == -1)
		fatal("fork: %s", strerror(errno));
	if (pid != 0) {
		(void) ct_tmpl_clear(tmpl);
		(void) close(tmpl);
	} else {
		int vfd = open("/dev/viona", O_RDWR);

		if (vfd < 0)
			fatal("open /dev/viona: %s", strerror(errno));
		if (zone_enter(zid) != 0)
			fatal("zone_enter: %s", strerror(errno));
		status = in_zone(gzvm, vfd, inside, outside) == 0 ?
		    EXIT_SUCCESS : EXIT_FAILURE;
		(void) fflush(stdout);
		_exit(status);
	}
	while (waitpid(pid, &status, 0) != pid) {
		if (errno != EINTR)
			fatal("waitpid: %s", strerror(errno));
	}
	cleanup();

	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		fatal("checks in zone %s failed", argv[1]);
	(void) printf("PASS %s\n", test_name);
	return (EXIT_SUCCESS);
}
