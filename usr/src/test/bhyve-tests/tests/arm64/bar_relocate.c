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
 * Two vCPUs move one PCI BAR at once, and the guest then checks that the BAR
 * decodes where it was last placed and nowhere else (payload_bar_relocate.S).
 * BAR decoding is done by bhyve, so this runs bhyve with the payload as its
 * bootrom and the UART on stdio.  The test passes if the guest printed its
 * pass message and powered off, and bhyve never reported a BAR that it could
 * not register or remove: no BAR in this VM overlaps another range, so such a
 * report means bhyve's ranges and BAR addresses disagree.
 *
 * Usage: bar_relocate [path-to-bhyve]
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
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/vmm.h>
#include <vmmapi.h>

#define	TIMEOUT_SECS	300
#define	PASS_MSG	"bar_relocate: guest checks passed"

extern const char payload_data[];
extern const uint32_t payload_size;

static const char *test_name = "bar_relocate";
static char rom[] = "/var/tmp/bar_relocate.XXXXXX";
static char vmname[VM_MAX_NAMELEN];
static char out[64 * 1024];
static size_t outlen;

/* bhyve destroys the VM when the guest stops, but not if bhyve dies. */
static void
cleanup(void)
{
	struct vmctx *ctx;

	if (vmname[0] != '\0' && (ctx = vm_open(vmname)) != NULL)
		vm_destroy(ctx);
	(void) unlink(rom);
}

static void __NORETURN
fatal(const char *fmt, ...)
{
	va_list ap;

	if (outlen != 0)
		(void) printf("bhyve output:\n%s\n", out);
	(void) printf("FAIL %s: ", test_name);
	va_start(ap, fmt);
	(void) vprintf(fmt, ap);
	va_end(ap);
	(void) printf("\n");
	cleanup();
	exit(EXIT_FAILURE);
}

static pid_t
start_bhyve(const char *bhyve, int outfd)
{
	char bootrom[MAXPATHLEN];
	pid_t pid;
	int fd;

	(void) snprintf(bootrom, sizeof (bootrom), "bootrom=%s", rom);
	(void) fflush(stdout);
	if ((pid = fork()) == -1)
		fatal("fork: %s", strerror(errno));
	if (pid != 0)
		return (pid);

	if ((fd = open("/dev/null", O_RDONLY)) >= 0)
		(void) dup2(fd, STDIN_FILENO);
	(void) dup2(outfd, STDOUT_FILENO);
	(void) dup2(outfd, STDERR_FILENO);
	(void) execl(bhyve, "bhyve", "-c", "2", "-m", "64M",
	    "-s", "0,hostbridge", "-s", "1,virtio-rnd",
	    "-o", bootrom, "-o", "console=stdio", vmname, NULL);
	(void) fprintf(stderr, "exec %s: %s\n", bhyve, strerror(errno));
	_exit(127);
}

int
main(int argc, char *argv[])
{
	const char *bhyve = argc > 1 ? argv[1] : "/usr/sbin/bhyve";
	struct pollfd pfd;
	uint_t secs = 0;
	int fd, pipefd[2], status;
	pid_t pid;

	if ((fd = mkstemp(rom)) < 0)
		fatal("mkstemp: %s", strerror(errno));
	if (write(fd, payload_data, payload_size) != (ssize_t)payload_size)
		fatal("write %s: %s", rom, strerror(errno));
	(void) close(fd);

	(void) snprintf(vmname, sizeof (vmname), "bhyve-test-%s-%d",
	    test_name, getpid());
	if (pipe(pipefd) != 0)
		fatal("pipe: %s", strerror(errno));
	pid = start_bhyve(bhyve, pipefd[1]);
	(void) close(pipefd[1]);

	/* Collect bhyve's output until it exits and the pipe closes. */
	pfd.fd = pipefd[0];
	pfd.events = POLLIN;
	for (;;) {
		ssize_t n;
		int r = poll(&pfd, 1, 1000);

		if (r < 0 && errno != EINTR)
			fatal("poll: %s", strerror(errno));
		if (r == 0 && ++secs >= TIMEOUT_SECS) {
			(void) kill(pid, SIGKILL);
			(void) waitpid(pid, &status, 0);
			fatal("bhyve still running after %u seconds", secs);
		}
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
			fatal("read: %s", strerror(errno));
		if (n > 0 && outlen < sizeof (out) - 1)
			outlen += (size_t)n;
	}
	out[outlen] = '\0';
	(void) close(pipefd[0]);
	if (waitpid(pid, &status, 0) != pid)
		fatal("waitpid: %s", strerror(errno));
	cleanup();

	if (WIFSIGNALED(status))
		fatal("bhyve died on signal %d", WTERMSIG(status));
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 1)
		fatal("bhyve status 0x%x", status);
	if (strstr(out, "overlaps another range") != NULL ||
	    strstr(out, "was not registered") != NULL)
		fatal("bhyve's BAR ranges disagree with the BAR addresses");
	if (strstr(out, PASS_MSG) == NULL)
		fatal("the guest did not pass its checks");

	(void) printf("PASS %s\n", test_name);
	return (EXIT_SUCCESS);
}
