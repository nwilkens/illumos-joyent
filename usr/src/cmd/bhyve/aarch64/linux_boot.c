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
 * Direct boot of an arm64 Linux kernel Image, as described in the kernel's
 * Documentation/arch/arm64/booting.rst.  The kernel goes at the start of
 * guest memory, the device tree in the last 2 MiB block, and the initrd
 * just below the device tree.
 */

#include <sys/types.h>
#include <sys/stat.h>

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include <vmmapi.h>

#include "linux_boot.h"

#define	ARM64_IMAGE_MAGIC	0x644d5241U	/* "ARM\x64" */
#define	ARM64_IMAGE_HDR_SIZE	64
#define	ARM64_IMAGE_BE		0x1ULL

#define	SZ_4K			0x1000ULL
#define	SZ_2M			0x200000ULL

static uint64_t
le64(const uint8_t *p)
{
	uint64_t v = 0;

	for (uint_t i = 0; i < 8; i++)
		v |= (uint64_t)p[i] << (i * 8);
	return (v);
}

static uint32_t
le32(const uint8_t *p)
{
	return ((uint32_t)p[0] | (uint32_t)p[1] << 8 |
	    (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24);
}

static int
open_image(const char *path, off_t *sizep)
{
	struct stat st;
	int fd;

	if ((fd = open(path, O_RDONLY)) < 0) {
		warn("cannot open %s", path);
		return (-1);
	}
	if (fstat(fd, &st) != 0) {
		warn("cannot stat %s", path);
		(void) close(fd);
		return (-1);
	}
	if (!S_ISREG(st.st_mode)) {
		warnx("%s is not a regular file", path);
		(void) close(fd);
		return (-1);
	}
	*sizep = st.st_size;
	return (fd);
}

/*
 * Copy len bytes of the file into guest memory at gpa, which the caller has
 * already checked lies within guest RAM.
 */
static int
load_image(struct vmctx *ctx, int fd, const char *path, uint64_t gpa,
    size_t len)
{
	uint8_t *dst;
	size_t done = 0;

	if ((dst = vm_map_gpa(ctx, gpa, len)) == NULL) {
		warnx("cannot map 0x%lx bytes at 0x%lx for %s", len, gpa,
		    path);
		return (EFAULT);
	}

	while (done < len) {
		ssize_t n = pread(fd, dst + done, len - done, (off_t)done);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			warn("cannot read %s", path);
			return (EIO);
		}
		if (n == 0) {
			warnx("%s shrank while it was read", path);
			return (EIO);
		}
		done += (size_t)n;
	}
	return (0);
}

static int
check_header(int fd, const char *path, off_t size, uint64_t *text_offsetp,
    uint64_t *image_sizep)
{
	uint8_t hdr[ARM64_IMAGE_HDR_SIZE];
	uint64_t text_offset, image_size, flags;

	if (size < ARM64_IMAGE_HDR_SIZE ||
	    pread(fd, hdr, sizeof (hdr), 0) != sizeof (hdr)) {
		warnx("%s is too short to be a kernel Image", path);
		return (EINVAL);
	}

	if (le32(hdr + 56) != ARM64_IMAGE_MAGIC) {
		if (hdr[0] == 0x1f && hdr[1] == 0x8b) {
			warnx("%s is compressed; boot the uncompressed Image",
			    path);
		} else {
			warnx("%s is not an arm64 Linux kernel Image", path);
		}
		return (EINVAL);
	}

	text_offset = le64(hdr + 8);
	image_size = le64(hdr + 16);
	flags = le64(hdr + 24);

	if ((flags & ARM64_IMAGE_BE) != 0) {
		warnx("%s is a big-endian kernel", path);
		return (ENOTSUP);
	}
	/* Kernels before 3.17 leave image_size zero and are not supported. */
	if (image_size == 0 || image_size < (uint64_t)size) {
		warnx("%s has an invalid image size 0x%lx", path, image_size);
		return (EINVAL);
	}
	if (text_offset >= SZ_2M) {
		warnx("%s has an invalid text offset 0x%lx", path,
		    text_offset);
		return (EINVAL);
	}

	*text_offsetp = text_offset;
	*image_sizep = image_size;
	return (0);
}

int
linux_boot_load(struct vmctx *ctx, const char *kernel, const char *initrd,
    size_t fdt_size, struct linux_boot *lb)
{
	uint64_t base, end, kload, kend, fdt, text_offset, image_size;
	off_t ksize, isize = 0;
	int kfd, ifd = -1, error;

	base = vm_get_highmem_base(ctx);
	end = base + vm_get_highmem_size(ctx);

	if ((kfd = open_image(kernel, &ksize)) < 0)
		return (EINVAL);

	error = check_header(kfd, kernel, ksize, &text_offset, &image_size);
	if (error != 0)
		goto out;

	kload = base + text_offset;
	if (image_size > end - kload) {
		warnx("%s does not fit in guest memory", kernel);
		error = ENOMEM;
		goto out;
	}
	kend = kload + image_size;

	/*
	 * The device tree must not share a 2 MiB block with anything that the
	 * kernel maps differently, so it gets the last block to itself.
	 */
	fdt = (end & ~(SZ_2M - 1)) - SZ_2M;
	if (fdt_size > SZ_2M || fdt < kend) {
		warnx("guest memory is too small for %s", kernel);
		error = ENOMEM;
		goto out;
	}

	lb->lb_entry = kload;
	lb->lb_fdt = fdt;
	lb->lb_initrd_start = lb->lb_initrd_end = fdt;

	if (initrd != NULL) {
		if ((ifd = open_image(initrd, &isize)) < 0) {
			error = EINVAL;
			goto out;
		}
		if ((uint64_t)isize > fdt - kend) {
			warnx("guest memory is too small for %s and %s",
			    kernel, initrd);
			error = ENOMEM;
			goto out;
		}
		lb->lb_initrd_start = (fdt - (uint64_t)isize) & ~(SZ_4K - 1);
		lb->lb_initrd_end = lb->lb_initrd_start + (uint64_t)isize;
		if (lb->lb_initrd_start < kend) {
			warnx("guest memory is too small for %s and %s",
			    kernel, initrd);
			error = ENOMEM;
			goto out;
		}
	}

	error = load_image(ctx, kfd, kernel, kload, (size_t)ksize);
	if (error == 0 && ifd >= 0) {
		error = load_image(ctx, ifd, initrd, lb->lb_initrd_start,
		    (size_t)isize);
	}

out:
	(void) close(kfd);
	if (ifd >= 0)
		(void) close(ifd);
	return (error);
}
