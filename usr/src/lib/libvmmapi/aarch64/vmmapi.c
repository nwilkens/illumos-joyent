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

#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>

#include <errno.h>
#include <fcntl.h>
#include <libutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "vmmapi.h"

#define	VMM_INST_DIR	"/dev/vmm/"
#define	VM_SYSMEM	0
#define	MB		(1024UL * 1024)

struct vmctx {
	int		fd;
	int		memflags;
	uint64_t	mem_gpa;
	size_t		mem_len;
	char		*mem_base;
	char		name[VM_MAX_NAMELEN];
};

struct vcpu {
	struct vmctx	*ctx;
	int		vcpuid;
};

static int
vm_do_ctl(int cmd, void *req)
{
	int fd, err;

	fd = open(VMM_CTL_DEV, O_EXCL | O_RDWR);
	if (fd < 0)
		return (-1);
	if (ioctl(fd, cmd, req) != 0) {
		err = errno;
		(void) close(fd);
		errno = err;
		return (-1);
	}
	(void) close(fd);
	return (0);
}

int
vm_create(const char *name, uint64_t flags)
{
	struct vm_create_req req;

	bzero(&req, sizeof (req));
	if (strlcpy(req.name, name, sizeof (req.name)) >= sizeof (req.name)) {
		errno = ENAMETOOLONG;
		return (-1);
	}
	req.flags = flags;
	return (vm_do_ctl(VMM_CREATE_VM, &req));
}

struct vmctx *
vm_open(const char *name)
{
	char path[sizeof (VMM_INST_DIR) + VM_MAX_NAMELEN];
	struct vmctx *ctx;

	if (strlen(name) >= VM_MAX_NAMELEN) {
		errno = ENAMETOOLONG;
		return (NULL);
	}
	if ((ctx = calloc(1, sizeof (*ctx))) == NULL)
		return (NULL);
	(void) strlcpy(ctx->name, name, sizeof (ctx->name));
	(void) snprintf(path, sizeof (path), VMM_INST_DIR "%s", name);
	if ((ctx->fd = open(path, O_RDWR)) < 0) {
		int err = errno;

		free(ctx);
		errno = err;
		return (NULL);
	}
	return (ctx);
}

static void
vm_unmap_memory(struct vmctx *ctx)
{
	if (ctx->mem_base != NULL) {
		(void) munmap(ctx->mem_base, ctx->mem_len);
		ctx->mem_base = NULL;
	}
}

void
vm_close(struct vmctx *ctx)
{
	vm_unmap_memory(ctx);
	(void) close(ctx->fd);
	free(ctx);
}

void
vm_destroy(struct vmctx *ctx)
{
	vm_unmap_memory(ctx);
	(void) ioctl(ctx->fd, VM_DESTROY_SELF, 0);
	(void) close(ctx->fd);
	free(ctx);
}

const char *
vm_get_name(struct vmctx *ctx)
{
	return (ctx->name);
}

int
vm_get_device_fd(struct vmctx *ctx)
{
	return (ctx->fd);
}

struct vcpu *
vm_vcpu_open(struct vmctx *ctx, int vcpuid)
{
	struct vcpu *vcpu;

	if ((vcpu = malloc(sizeof (*vcpu))) == NULL)
		return (NULL);
	vcpu->ctx = ctx;
	vcpu->vcpuid = vcpuid;
	return (vcpu);
}

void
vm_vcpu_close(struct vcpu *vcpu)
{
	free(vcpu);
}

int
vcpu_id(struct vcpu *vcpu)
{
	return (vcpu->vcpuid);
}

struct vmctx *
vcpu_ctx(struct vcpu *vcpu)
{
	return (vcpu->ctx);
}

int
vm_alloc_memseg(struct vmctx *ctx, int segid, size_t len, const char *name)
{
	struct vm_memseg seg;

	bzero(&seg, sizeof (seg));
	seg.segid = segid;
	seg.len = len;
	if (name != NULL &&
	    strlcpy(seg.name, name, sizeof (seg.name)) >= sizeof (seg.name)) {
		errno = ENAMETOOLONG;
		return (-1);
	}
	return (ioctl(ctx->fd, VM_ALLOC_MEMSEG, &seg));
}

int
vm_get_memseg(struct vmctx *ctx, int segid, size_t *lenp, char *name,
    size_t namesiz)
{
	struct vm_memseg seg;

	bzero(&seg, sizeof (seg));
	seg.segid = segid;
	if (ioctl(ctx->fd, VM_GET_MEMSEG, &seg) != 0)
		return (-1);
	*lenp = seg.len;
	if (name != NULL && strlcpy(name, seg.name, namesiz) >= namesiz) {
		errno = ENAMETOOLONG;
		return (-1);
	}
	return (0);
}

int
vm_mmap_memseg(struct vmctx *ctx, uint64_t gpa, int segid, off_t off,
    size_t len, int prot)
{
	struct vm_memmap mm;

	bzero(&mm, sizeof (mm));
	mm.gpa = gpa;
	mm.segid = segid;
	mm.segoff = off;
	mm.len = len;
	mm.prot = prot;
	if ((ctx->memflags & VM_MEM_F_WIRED) != 0)
		mm.flags |= VM_MEMMAP_F_WIRED;
	return (ioctl(ctx->fd, VM_MMAP_MEMSEG, &mm));
}

int
vm_munmap_memseg(struct vmctx *ctx, uint64_t gpa, size_t len)
{
	struct vm_munmap mu;

	bzero(&mu, sizeof (mu));
	mu.gpa = gpa;
	mu.len = len;
	return (ioctl(ctx->fd, VM_MUNMAP_MEMSEG, &mu));
}

int
vm_get_devmem_offset(struct vmctx *ctx, int segid, off_t *mapoff)
{
	struct vm_devmem_offset vdo;

	bzero(&vdo, sizeof (vdo));
	vdo.segid = segid;
	if (ioctl(ctx->fd, VM_DEVMEM_GETOFFSET, &vdo) != 0)
		return (-1);
	*mapoff = vdo.offset;
	return (0);
}

int
vm_parse_memsize(const char *opt, size_t *ret_memsize)
{
	char *endptr;
	size_t optval;

	errno = 0;
	optval = strtoul(opt, &endptr, 0);
	if (*opt != '\0' && *endptr == '\0' && errno == 0) {
		/* Values below a megabyte are in megabytes. */
		if (optval < MB) {
			optval *= MB;
		}
		*ret_memsize = optval;
		return (0);
	}
	return (expand_number(opt, ret_memsize));
}

void
vm_set_memflags(struct vmctx *ctx, int flags)
{
	ctx->memflags = flags;
}

int
vm_get_memflags(struct vmctx *ctx)
{
	return (ctx->memflags);
}

int
vm_setup_memory(struct vmctx *ctx, size_t len, enum vm_mmap_style vms)
{
	const uint64_t gpa = VM_HIGHMEM_BASE;
	void *base;

	if (vms != VM_MMAP_ALL || len == 0) {
		errno = EINVAL;
		return (-1);
	}
	if (ctx->mem_base != NULL) {
		errno = EEXIST;
		return (-1);
	}
	if (vm_alloc_memseg(ctx, VM_SYSMEM, len, NULL) != 0)
		return (-1);
	if (vm_mmap_memseg(ctx, gpa, VM_SYSMEM, 0, len,
	    PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
		return (-1);

	/* Offsets below the devmem range map guest physical addresses. */
	base = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, ctx->fd,
	    (off_t)gpa);
	if (base == MAP_FAILED)
		return (-1);

	ctx->mem_base = base;
	ctx->mem_gpa = gpa;
	ctx->mem_len = len;
	return (0);
}

uint32_t
vm_get_lowmem_limit(struct vmctx *ctx __unused)
{
	return (0);
}

size_t
vm_get_lowmem_size(struct vmctx *ctx __unused)
{
	return (0);
}

uint64_t
vm_get_highmem_base(struct vmctx *ctx __unused)
{
	return (VM_HIGHMEM_BASE);
}

size_t
vm_get_highmem_size(struct vmctx *ctx)
{
	return (ctx->mem_len);
}

void *
vm_map_gpa(struct vmctx *ctx, uint64_t gpa, size_t len)
{
	if (ctx->mem_base == NULL || gpa < ctx->mem_gpa ||
	    gpa - ctx->mem_gpa > ctx->mem_len ||
	    len > ctx->mem_len - (gpa - ctx->mem_gpa))
		return (NULL);
	return (ctx->mem_base + (gpa - ctx->mem_gpa));
}

int
vm_set_register(struct vcpu *vcpu, int reg, uint64_t val)
{
	struct vm_register vmreg;

	bzero(&vmreg, sizeof (vmreg));
	vmreg.cpuid = vcpu->vcpuid;
	vmreg.regnum = reg;
	vmreg.regval = val;
	return (ioctl(vcpu->ctx->fd, VM_SET_REGISTER, &vmreg));
}

int
vm_get_register(struct vcpu *vcpu, int reg, uint64_t *retval)
{
	struct vm_register vmreg;

	bzero(&vmreg, sizeof (vmreg));
	vmreg.cpuid = vcpu->vcpuid;
	vmreg.regnum = reg;
	if (ioctl(vcpu->ctx->fd, VM_GET_REGISTER, &vmreg) != 0)
		return (-1);
	*retval = vmreg.regval;
	return (0);
}

int
vm_activate_cpu(struct vcpu *vcpu)
{
	struct vm_activate_cpu ac;

	bzero(&ac, sizeof (ac));
	ac.vcpuid = vcpu->vcpuid;
	return (ioctl(vcpu->ctx->fd, VM_ACTIVATE_CPU, &ac));
}

int
vm_get_run_state(struct vcpu *vcpu, enum vcpu_run_state *state)
{
	struct vm_run_state rs;
	int error;

	bzero(&rs, sizeof (rs));
	rs.vcpuid = vcpu->vcpuid;
	error = ioctl(vcpu->ctx->fd, VM_GET_RUN_STATE, &rs);
	if (error == 0)
		*state = rs.state;
	return (error);
}

int
vm_set_run_state(struct vcpu *vcpu, enum vcpu_run_state state)
{
	struct vm_run_state rs;

	bzero(&rs, sizeof (rs));
	rs.vcpuid = vcpu->vcpuid;
	rs.state = state;
	return (ioctl(vcpu->ctx->fd, VM_SET_RUN_STATE, &rs));
}

int
vm_get_topology(struct vmctx *ctx, uint16_t *sockets, uint16_t *cores,
    uint16_t *threads, uint16_t *maxcpus)
{
	struct vm_cpu_topology topo;
	int error;

	bzero(&topo, sizeof (topo));
	error = ioctl(ctx->fd, VM_GET_TOPOLOGY, &topo);
	if (error == 0) {
		*sockets = topo.sockets;
		*cores = topo.cores;
		*threads = topo.threads;
		*maxcpus = topo.maxcpus;
	}
	return (error);
}

/*
 * The vCPU's exit statistics, in a buffer that stays valid until the calling
 * thread's next call.
 */
uint64_t *
vm_get_stats(struct vcpu *vcpu, struct timeval *ret_tv, int *ret_entries)
{
	static __thread struct vm_stats vmstats;

	bzero(&vmstats, sizeof (vmstats));
	vmstats.cpuid = vcpu->vcpuid;
	vmstats.index = 0;
	if (ioctl(vcpu->ctx->fd, VM_STATS_IOC, &vmstats) != 0)
		return (NULL);
	if (ret_entries != NULL)
		*ret_entries = vmstats.num_entries;
	if (ret_tv != NULL)
		*ret_tv = vmstats.tv;
	return (vmstats.statbuf);
}

const char *
vm_get_stat_desc(struct vmctx *ctx, int index)
{
	static __thread struct vm_stat_desc statdesc;

	bzero(&statdesc, sizeof (statdesc));
	statdesc.index = index;
	if (ioctl(ctx->fd, VM_STAT_DESC, &statdesc) != 0)
		return (NULL);
	return (statdesc.desc);
}

int
vm_run(struct vcpu *vcpu, const struct vm_entry *entry, struct vm_exit *exit)
{
	struct vm_entry ent;

	bcopy(entry, &ent, sizeof (ent));
	ent.cpuid = vcpu->vcpuid;
	ent.exit_data = exit;
	return (ioctl(vcpu->ctx->fd, VM_RUN, &ent));
}

int
vm_suspend(struct vmctx *ctx, enum vm_suspend_how how)
{
	struct vm_suspend vs;

	bzero(&vs, sizeof (vs));
	vs.how = how;
	vs.source = -1;
	return (ioctl(ctx->fd, VM_SUSPEND, &vs));
}

int
vm_attach_vgic(struct vmctx *ctx, uint64_t dist_start, size_t dist_size,
    uint64_t redist_start, size_t redist_size)
{
	struct vm_vgic_descr vd;

	bzero(&vd, sizeof (vd));
	vd.vgd_version = VM_VGIC_V3;
	vd.vgd_dist_start = dist_start;
	vd.vgd_dist_size = dist_size;
	vd.vgd_redist_start = redist_start;
	vd.vgd_redist_size = redist_size;
	return (ioctl(ctx->fd, VM_ATTACH_VGIC, &vd));
}

static int
vm_irq_ioctl(struct vmctx *ctx, int cmd, uint32_t irq)
{
	struct vm_irq vi;

	bzero(&vi, sizeof (vi));
	vi.irq = irq;
	return (ioctl(ctx->fd, cmd, &vi));
}

int
vm_assert_irq(struct vmctx *ctx, uint32_t irq)
{
	return (vm_irq_ioctl(ctx, VM_ASSERT_IRQ, irq));
}

int
vm_deassert_irq(struct vmctx *ctx, uint32_t irq)
{
	return (vm_irq_ioctl(ctx, VM_DEASSERT_IRQ, irq));
}

int
vm_pulse_irq(struct vmctx *ctx, uint32_t irq)
{
	return (vm_irq_ioctl(ctx, VM_PULSE_IRQ, irq));
}

int
vm_raise_msi(struct vmctx *ctx, uint64_t addr, uint64_t msg)
{
	struct vm_msi vmsi;

	bzero(&vmsi, sizeof (vmsi));
	vmsi.addr = addr;
	vmsi.msg = msg;
	return (ioctl(ctx->fd, VM_RAISE_MSI, &vmsi));
}
