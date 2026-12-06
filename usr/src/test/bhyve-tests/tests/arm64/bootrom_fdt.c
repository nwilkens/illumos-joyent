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
 * bhyve places the device tree at the first 1 MiB boundary past the bootrom,
 * so that U-Boot (under 1 MiB, device tree expected at RAM + 1 MiB) and edk2
 * (2 MiB) both fit.  This runs bhyve with payload_bootrom_fdt.S padded to
 * several sizes; the guest checks x0 and the device tree magic.  A bootrom
 * over the 16 MiB limit must be refused.
 *
 * Usage: bootrom_fdt [path-to-bhyve]
 */

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/param.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/vmm.h>
#include <vmmapi.h>

#define	TIMEOUT_SECS	60
#define	MIB		(1024 * 1024)
#define	PASS_MSG	"bootrom_fdt: guest checks passed"
#define	SIZE_MARKER	"ROMSIZE:"

extern const char payload_data[];
extern const uint32_t payload_size;

static const struct {
	size_t		bc_size;	/* 0: the payload's own size */
	const char	*bc_refusal;	/* NULL: the guest must pass */
} cases[] = {
	{ 0, NULL },
	{ MIB, NULL },
	{ MIB + 1, NULL },
	{ MIB + 4096, NULL },
	{ 2 * MIB, NULL },
	{ 16 * MIB, NULL },
	{ 16 * MIB + 1, "larger than 16 MiB" },
};

static const char *test_name = "bootrom_fdt";
static char rom[] = "/var/tmp/bootrom_fdt.XXXXXX";
static char vmname[VM_MAX_NAMELEN];
static char out[64 * 1024];
static size_t outlen;
static pid_t child = -1;

/* bhyve destroys the VM when the guest stops, but not if bhyve dies. */
static void
destroy_vm(void)
{
	struct vmctx *ctx;

	if (vmname[0] != '\0' && (ctx = vm_open(vmname)) != NULL)
		vm_destroy(ctx);
}

static void __NORETURN
fatal(size_t size, const char *fmt, ...)
{
	va_list ap;

	if (outlen != 0)
		(void) printf("bhyve output:\n%s\n", out);
	(void) printf("FAIL %s (bootrom of %zu bytes): ", test_name, size);
	va_start(ap, fmt);
	(void) vprintf(fmt, ap);
	va_end(ap);
	(void) printf("\n");
	if (child != -1) {
		(void) kill(child, SIGKILL);
		(void) waitpid(child, NULL, 0);
	}
	destroy_vm();
	(void) unlink(rom);
	exit(EXIT_FAILURE);
}

static void
write_rom(size_t size)
{
	const char *marker = SIZE_MARKER;
	size_t mlen = strlen(marker);
	uint64_t size64 = size;
	char *buf;
	size_t i;
	int fd;

	if (size < payload_size)
		fatal(size, "the payload is %u bytes", payload_size);
	if ((buf = calloc(1, size)) == NULL)
		fatal(size, "calloc: %s", strerror(errno));
	(void) memcpy(buf, payload_data, payload_size);
	for (i = 0; i + mlen + sizeof (size64) <= payload_size; i++) {
		if (memcmp(buf + i, marker, mlen) == 0)
			break;
	}
	if (i + mlen + sizeof (size64) > payload_size)
		fatal(size, "no %s marker in the payload", marker);
	(void) memcpy(buf + i + mlen, &size64, sizeof (size64));

	if ((fd = open(rom, O_WRONLY | O_TRUNC)) < 0)
		fatal(size, "open %s: %s", rom, strerror(errno));
	if (write(fd, buf, size) != (ssize_t)size)
		fatal(size, "write %s: %s", rom, strerror(errno));
	(void) close(fd);
	free(buf);
}

static pid_t
start_bhyve(const char *bhyve, int outfd, size_t size)
{
	char bootrom[MAXPATHLEN];
	pid_t pid;
	int fd;

	(void) snprintf(bootrom, sizeof (bootrom), "bootrom=%s", rom);
	(void) fflush(stdout);
	if ((pid = fork()) == -1)
		fatal(size, "fork: %s", strerror(errno));
	if (pid != 0)
		return (pid);

	if ((fd = open("/dev/null", O_RDONLY)) >= 0)
		(void) dup2(fd, STDIN_FILENO);
	(void) dup2(outfd, STDOUT_FILENO);
	(void) dup2(outfd, STDERR_FILENO);
	(void) execl(bhyve, "bhyve", "-c", "1", "-m", "64M",
	    "-s", "0,hostbridge", "-o", bootrom, "-o", "console=stdio",
	    vmname, NULL);
	(void) fprintf(stderr, "exec %s: %s\n", bhyve, strerror(errno));
	_exit(127);
}

/* Run bhyve until it exits, collecting its output; return its status. */
static int
run_bhyve(const char *bhyve, size_t size)
{
	hrtime_t deadline = gethrtime() + (hrtime_t)TIMEOUT_SECS * NANOSEC;
	struct pollfd pfd;
	int pipefd[2], status;
	pid_t pid;

	outlen = 0;
	out[0] = '\0';
	if (pipe(pipefd) != 0)
		fatal(size, "pipe: %s", strerror(errno));
	child = start_bhyve(bhyve, pipefd[1], size);
	(void) close(pipefd[1]);

	pfd.fd = pipefd[0];
	pfd.events = POLLIN;
	for (;;) {
		ssize_t n;
		int r;

		if (gethrtime() > deadline)
			fatal(size, "bhyve still running after %u seconds",
			    TIMEOUT_SECS);
		r = poll(&pfd, 1, 1000);
		if (r < 0 && errno != EINTR)
			fatal(size, "poll: %s", strerror(errno));
		if (r <= 0)
			continue;
		if (outlen < sizeof (out) - 1) {
			n = read(pipefd[0], out + outlen,
			    sizeof (out) - 1 - outlen);
		} else {
			char discard[512];

			n = read(pipefd[0], discard, sizeof (discard));
		}
		if (n == 0)
			break;
		if (n < 0 && errno != EINTR && errno != EAGAIN)
			fatal(size, "read: %s", strerror(errno));
		if (n > 0 && outlen < sizeof (out) - 1)
			outlen += (size_t)n;
	}
	out[outlen] = '\0';
	(void) close(pipefd[0]);

	while ((pid = waitpid(child, &status, WNOHANG)) == 0) {
		if (gethrtime() > deadline)
			fatal(size, "bhyve did not exit after closing its "
			    "output");
		(void) poll(NULL, 0, 100);
	}
	if (pid != child)
		fatal(size, "waitpid: %s", strerror(errno));
	child = -1;
	destroy_vm();
	if (WIFSIGNALED(status))
		fatal(size, "bhyve died on signal %d", WTERMSIG(status));
	if (!WIFEXITED(status))
		fatal(size, "bhyve status 0x%x", status);
	return (WEXITSTATUS(status));
}

int
main(int argc, char *argv[])
{
	const char *bhyve = argc > 1 ? argv[1] : "/usr/sbin/bhyve";
	struct vmctx *ctx;
	uint_t i;
	int fd;

	if ((fd = mkstemp(rom)) < 0)
		fatal(0, "mkstemp: %s", strerror(errno));
	(void) close(fd);

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		size_t size = cases[i].bc_size != 0 ?
		    cases[i].bc_size : payload_size;
		int rc;

		write_rom(size);
		(void) snprintf(vmname, sizeof (vmname),
		    "bhyve-test-%s-%d-%u", test_name, getpid(), i);
		if ((ctx = vm_open(vmname)) != NULL) {
			vm_close(ctx);
			vmname[0] = '\0';
			fatal(size, "a VM with this test's name exists");
		}
		rc = run_bhyve(bhyve, size);

		if (cases[i].bc_refusal != NULL) {
			if (rc == 0 || strstr(out, PASS_MSG) != NULL ||
			    strstr(out, cases[i].bc_refusal) == NULL)
				fatal(size, "bhyve did not refuse the bootrom");
			continue;
		}
		if (rc == 0)
			fatal(size, "the guest found no device tree at x0");
		if (rc != 1 || strstr(out, PASS_MSG) == NULL)
			fatal(size, "bhyve exit status %d", rc);
	}

	(void) unlink(rom);
	(void) printf("PASS %s\n", test_name);
	return (EXIT_SUCCESS);
}
