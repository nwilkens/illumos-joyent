/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2019-2020 Ruslan Bukin <br@bsdpad.com>
 *
 * This software was developed by SRI International and the University of
 * Cambridge Computer Laboratory (Department of Computer Science and
 * Technology) under DARPA contract HR0011-18-C-0016 ("ECATS"), as part of the
 * DARPA SSITH research programme.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/*
 * Copyright 2026 Edgecast Cloud LLC.
 */

/*
 * SMMUv3 translation domains: an address space for one device, made of an
 * ASID, a context descriptor, stage 1 tables and an arena of I/O addresses.
 *
 * sd_lock protects the tables, the tree of mappings and the counters.  It
 * is not held while commands are issued; sd_refs counts the operations in
 * progress so that smmu_dom_destroy() can wait for them.  An I/O address
 * goes back to the arena only after the SMMU has been told to forget its
 * translation, and every allocation of more than one page is followed by a
 * page that is never mapped.
 *
 * A domain is limited in how much it can have mapped at once, in how many
 * mappings, and in how many tables.  By default that is as many bytes as
 * the machine has memory, one mapping for every 16 pages of it, and the
 * tables that takes.  smmu_dom_maxbytes and smmu_dom_maxmaps, when set,
 * replace the first two for domains created afterwards.
 *
 * Translation works on whole pages.  A buffer that does not start or end on
 * a page boundary shares its first or last page with whatever else is in
 * that page, and the device can reach all of it.  Callers that cannot
 * accept that have to give the device pages of its own.
 */

#include <sys/types.h>
#include <sys/atomic.h>
#include <sys/bitmap.h>
#include <sys/cmn_err.h>
#include <sys/ddi.h>
#include <sys/kmem.h>
#include <sys/smmu_impl.h>
#include <sys/sunddi.h>
#include <sys/sysmacros.h>
#include <sys/systm.h>

static int
smmu_map_cmp(const void *a, const void *b)
{
	const smmu_map_t *ma = a, *mb = b;

	if (ma->sm_iova < mb->sm_iova)
		return (-1);
	return (ma->sm_iova > mb->sm_iova);
}

/*
 * The context descriptor is written before anything points at it; word 0,
 * with the valid bit, last.  Faults terminate (S is clear) and are recorded
 * (R); HA and HD are clear so the SMMU never writes to the tables.
 */
static void
smmu_dom_cd_init(smmu_domain_t *dom)
{
	smmu_t *sc = dom->sd_sc;
	volatile uint64_t *cd = (volatile uint64_t *)dom->sd_cd.sd_va;
	/* IPS 5 is 48 bits, the widest address the tables here can hold. */
	uint_t ips = MIN(SMMU_IDR5_OAS(sc->smmu_idr5), 5);

	cd[1] = dom->sd_pt.spt_root->spp_dma.sd_pa & SMMU_CD1_TTB0;
	cd[2] = 0;
	cd[3] = SMMU_MAIR;
	smmu_sync_stores();
	cd[0] = SMMU_CD0_T0SZ(SMMU_PT_T0SZ) | SMMU_CD0_TG0_4K |
	    SMMU_CD0_IR0_WBWA | SMMU_CD0_OR0_WBWA | SMMU_CD0_SH0_IS |
	    SMMU_CD0_EPD1 | SMMU_CD0_VALID | SMMU_CD0_IPS(ips) |
	    SMMU_CD0_AA64 | SMMU_CD0_R | SMMU_CD0_A | SMMU_CD0_ASET |
	    SMMU_CD0_ASID(dom->sd_asid);
	smmu_sync_stores();
}

uint64_t smmu_dom_maxbytes = 0;
uint64_t smmu_dom_maxmaps = 0;

static boolean_t
smmu_dom_span_ok(uint64_t base, uint64_t len)
{
	return (base != 0 && len != 0 &&
	    ((base | len) & SMMU_PT_PAGEMASK) == 0 &&
	    base < (1ULL << SMMU_PT_IAS) &&
	    len <= (1ULL << SMMU_PT_IAS) - base);
}

/*
 * Create a domain whose I/O addresses are allocated from [base, base + len).
 */
int
smmu_dom_create(smmu_t *sc, uint64_t base, uint64_t len, smmu_domain_t **domp)
{
	smmu_domain_t *dom;
	char name[32];
	id_t asid;
	int err;

	if (!(sc->smmu_flags & SMMU_F_ENABLED))
		return (ENXIO);

	/*
	 * Stage 1 with AArch64 tables, the 4KB granule, little-endian walks
	 * and a fault model in which a fault can terminate.
	 */
	if (!(sc->smmu_idr0 & SMMU_IDR0_S1P) ||
	    !(SMMU_IDR0_TTF(sc->smmu_idr0) & SMMU_IDR0_TTF_AA64) ||
	    !(sc->smmu_idr5 & SMMU_IDR5_GRAN4K) ||
	    (SMMU_IDR0_TTENDIAN(sc->smmu_idr0) != SMMU_IDR0_TTENDIAN_MIXED &&
	    SMMU_IDR0_TTENDIAN(sc->smmu_idr0) != SMMU_IDR0_TTENDIAN_LITTLE) ||
	    SMMU_IDR0_STALL_MODEL(sc->smmu_idr0) == SMMU_IDR0_STALL_FORCED) {
		return (ENOTSUP);
	}

	if (!smmu_dom_span_ok(base, len))
		return (EINVAL);

	if ((asid = id_alloc_nosleep(sc->smmu_asids)) == -1)
		return (ENOSPC);

	dom = kmem_zalloc(sizeof (*dom), KM_SLEEP);
	dom->sd_sc = sc;
	dom->sd_asid = (uint16_t)asid;
	dom->sd_span[0].ss_base = base;
	dom->sd_span[0].ss_len = len;
	dom->sd_nspans = 1;
	dom->sd_maxbytes = (smmu_dom_maxbytes != 0) ? smmu_dom_maxbytes :
	    ptob((uint64_t)physmem);
	dom->sd_maxmaps = (smmu_dom_maxmaps != 0) ? smmu_dom_maxmaps :
	    MAX(SMMU_DOM_MINMAPS, physmem / 16);
	mutex_init(&dom->sd_lock, NULL, MUTEX_DRIVER, NULL);
	cv_init(&dom->sd_cv, NULL, CV_DRIVER, NULL);

	if ((err = smmu_pt_init(sc, &dom->sd_pt, &dom->sd_lock)) != 0)
		goto fail_lock;

	if ((err = smmu_dma_alloc(sc, SMMU_CD_SIZE, SMMU_CD_SIZE,
	    &dom->sd_cd)) != 0) {
		goto fail_pt;
	}
	/* Two tables for each 2MB that can be mapped. */
	dom->sd_pt.spt_maxtables = MIN(MAX(SMMU_DOM_MAXTABLES,
	    dom->sd_maxbytes >> 20), UINT_MAX);
	smmu_pt_reserve(&dom->sd_pt);
	smmu_dom_cd_init(dom);

	(void) snprintf(name, sizeof (name), "smmu%d_asid%d",
	    ddi_get_instance(sc->smmu_dip), (int)asid);
	dom->sd_arena = vmem_create(name, (void *)base, len, SMMU_PT_PAGESIZE,
	    NULL, NULL, NULL, 0, VM_SLEEP);

	avl_create(&dom->sd_maps, smmu_map_cmp, sizeof (smmu_map_t),
	    offsetof(smmu_map_t, sm_node));
	list_create(&dom->sd_resv, sizeof (smmu_map_t),
	    offsetof(smmu_map_t, sm_lnode));

	*domp = dom;
	return (0);

fail_pt:
	smmu_pt_fini(&dom->sd_pt);
fail_lock:
	cv_destroy(&dom->sd_cv);
	mutex_destroy(&dom->sd_lock);
	kmem_free(dom, sizeof (*dom));
	id_free(sc->smmu_asids, asid);
	return (err);
}

/*
 * Add [base, base + len), which is above the ranges the domain has, to its
 * I/O addresses.  Mappings go there when their constraints allow it, which
 * leaves the low addresses to those that need them.
 */
int
smmu_dom_add_span(smmu_domain_t *dom, uint64_t base, uint64_t len)
{
	const smmu_span_t *last = &dom->sd_span[dom->sd_nspans - 1];

	if (!smmu_dom_span_ok(base, len) ||
	    base < last->ss_base + last->ss_len) {
		return (EINVAL);
	}
	if (dom->sd_nspans == SMMU_DOM_MAXSPANS)
		return (ENOSPC);

	if (vmem_add(dom->sd_arena, (void *)base, len, VM_SLEEP) == NULL)
		return (ENOMEM);

	mutex_enter(&dom->sd_lock);
	dom->sd_span[dom->sd_nspans].ss_base = base;
	dom->sd_span[dom->sd_nspans].ss_len = len;
	dom->sd_nspans++;
	mutex_exit(&dom->sd_lock);

	return (0);
}

/*
 * Have devices with ATS on drop the translations they hold for npages
 * pages from iova, or all of them if npages is 0.  An invalidation covers
 * an aligned power of two of pages, so the smallest such span that holds
 * the range is used.  Returns ETIMEDOUT if a device did not answer.
 */
int
smmu_atc_invalidate(smmu_t *sc, const uint32_t *sids, uint_t nsids,
    uint64_t iova, uint64_t npages, smmu_cmd_flags_t flags)
{
	smmu_cmd_t cmds[SMMU_DOM_MAXATS];
	uint64_t addr = 0, size = SMMU_CMD_ATC_1_SIZE_ALL;

	if (nsids == 0)
		return (0);
	ASSERT3U(nsids, <=, SMMU_DOM_MAXATS);

	if (npages != 0) {
		uint64_t first = iova >> 12;
		uint64_t last = first + npages - 1;

		size = highbit(first ^ last);
		addr = (first & ~((1ULL << size) - 1)) << 12;
	}

	for (uint_t i = 0; i < nsids; i++) {
		cmds[i].scm_w[0] = SMMU_CMD_ATC_INV | SMMU_CMD_0_SID(sids[i]);
		cmds[i].scm_w[1] = SMMU_CMD_ATC_1_SIZE(size) |
		    (addr & SMMU_CMD_ATC_1_ADDR);
	}

	return (smmu_cmdq_submit(sc, cmds, nsids, flags | SMMU_CMDF_ATC));
}

/*
 * Tell the SMMU, and then the devices with ATS on, to forget what they have
 * cached for part of a domain, or for all of it if npages is 0.
 */
static int
smmu_dom_invalidate(smmu_domain_t *dom, uint64_t iova, uint64_t npages,
    smmu_cmd_flags_t flags)
{
	smmu_cmd_t cmds[SMMU_TLBI_MAXCMDS];
	uint32_t sids[SMMU_DOM_MAXATS];
	hrtime_t start = gethrtime();
	uint_t n, nsids;
	int err;

	if (npages == 0) {
		cmds[0].scm_w[0] = SMMU_CMD_TLBI_NH_ASID |
		    SMMU_CMD_TLBI_0_ASID(dom->sd_asid);
		cmds[0].scm_w[1] = 0;
		n = 1;
	} else {
		n = smmu_cmd_tlbi(dom->sd_sc, dom->sd_asid, iova, npages,
		    cmds);
	}

	if ((err = smmu_cmdq_submit(dom->sd_sc, cmds, n, flags)) != 0)
		return (err);

	mutex_enter(&dom->sd_lock);
	nsids = dom->sd_nats;
	bcopy(dom->sd_ats, sids, sizeof (sids));
	mutex_exit(&dom->sd_lock);

	err = smmu_atc_invalidate(dom->sd_sc, sids, nsids, iova, npages,
	    flags);

	mutex_enter(&dom->sd_lock);
	dom->sd_ninval++;
	dom->sd_inval_max = MAX(dom->sd_inval_max, gethrtime() - start);
	mutex_exit(&dom->sd_lock);

	return (err);
}

static int
smmu_dom_hold(smmu_domain_t *dom)
{
	mutex_enter(&dom->sd_lock);
	if (dom->sd_dying) {
		mutex_exit(&dom->sd_lock);
		return (ENXIO);
	}
	dom->sd_refs++;
	mutex_exit(&dom->sd_lock);
	return (0);
}

static void
smmu_dom_rele(smmu_domain_t *dom)
{
	mutex_enter(&dom->sd_lock);
	if (--dom->sd_refs == 0)
		cv_broadcast(&dom->sd_cv);
	mutex_exit(&dom->sd_lock);
}

/*
 * A stream that attaches keeps the domain from being destroyed.  One with
 * ATS on is also told of every unmap.
 */
int
smmu_dom_stream_hold(smmu_domain_t *dom, uint32_t sid, boolean_t ats)
{
	int err = 0;

	mutex_enter(&dom->sd_lock);
	if (dom->sd_dying) {
		err = ENXIO;
	} else if (ats && dom->sd_nats == SMMU_DOM_MAXATS) {
		err = ENOSPC;
	} else {
		dom->sd_nstreams++;
		if (ats)
			dom->sd_ats[dom->sd_nats++] = sid;
	}
	mutex_exit(&dom->sd_lock);

	return (err);
}

/*
 * Fails with EBUSY while a stream is attached or anything is mapped with
 * smmu_dom_map(), which includes a mapping whose invalidation failed.  If
 * the SMMU cannot be told to forget the domain, the domain is not freed.
 */
int
smmu_dom_destroy(smmu_domain_t *dom)
{
	smmu_t *sc = dom->sd_sc;
	smmu_map_t *m;

	mutex_enter(&dom->sd_lock);
	if (dom->sd_dying) {
		mutex_exit(&dom->sd_lock);
		return (EBUSY);
	}
	dom->sd_dying = B_TRUE;
	while (dom->sd_refs != 0)
		cv_wait(&dom->sd_cv, &dom->sd_lock);
	if (dom->sd_nmaps != 0 || dom->sd_nstreams != 0) {
		dom->sd_dying = B_FALSE;
		mutex_exit(&dom->sd_lock);
		return (EBUSY);
	}
	mutex_exit(&dom->sd_lock);

	if (smmu_dom_invalidate(dom, 0, 0, SMMU_CMDF_SLEEP) != 0)
		return (EIO);

	while ((m = list_remove_head(&dom->sd_resv)) != NULL) {
		vmem_xfree(dom->sd_arena, (void *)m->sm_iova, m->sm_len);
		kmem_free(m, sizeof (*m));
	}
	list_destroy(&dom->sd_resv);
	avl_destroy(&dom->sd_maps);
	vmem_destroy(dom->sd_arena);
	smmu_dma_free(&dom->sd_cd);
	smmu_pt_fini(&dom->sd_pt);
	cv_destroy(&dom->sd_cv);
	mutex_destroy(&dom->sd_lock);
	id_free(sc->smmu_asids, dom->sd_asid);
	kmem_free(dom, sizeof (*dom));

	return (0);
}

/*
 * Keep [base, base + len) out of the I/O addresses that smmu_dom_map() hands
 * out.  The parts outside the domain's ranges need nothing done.  A
 * reservation lasts as long as the domain.
 */
int
smmu_dom_reserve(smmu_domain_t *dom, uint64_t base, uint64_t len)
{
	if (len == 0 || ((base | len) & SMMU_PT_PAGEMASK) != 0 ||
	    len > UINT64_MAX - base) {
		return (EINVAL);
	}

	for (uint_t i = 0; i < dom->sd_nspans; i++) {
		const smmu_span_t *ss = &dom->sd_span[i];
		uint64_t first = MAX(base, ss->ss_base);
		uint64_t end = MIN(base + len, ss->ss_base + ss->ss_len);
		smmu_map_t *m;

		if (first >= end)
			continue;

		m = kmem_zalloc(sizeof (*m), KM_SLEEP);
		m->sm_iova = first;
		m->sm_len = end - first;

		if (vmem_xalloc(dom->sd_arena, m->sm_len, SMMU_PT_PAGESIZE, 0,
		    0, (void *)first, (void *)end, VM_NOSLEEP) == NULL) {
			kmem_free(m, sizeof (*m));
			return (EBUSY);
		}

		mutex_enter(&dom->sd_lock);
		list_insert_tail(&dom->sd_resv, m);
		mutex_exit(&dom->sd_lock);
	}

	return (0);
}

/*
 * Map memory at its own address, with 2MB blocks where it is aligned for
 * them, and keep the range out of the arena.  The mapping lasts as long as
 * the domain.
 */
int
smmu_dom_map_identity(smmu_domain_t *dom, uint64_t pa, uint64_t len,
    smmu_prot_t prot)
{
	int err;

	if ((err = smmu_dom_reserve(dom, pa, len)) != 0)
		return (err);

	mutex_enter(&dom->sd_lock);
	err = smmu_pt_map(&dom->sd_pt, pa, pa, len, prot | SMMU_PROT_BLOCK);
	mutex_exit(&dom->sd_lock);

	return (err);
}

/*
 * Map the memory that a list of DMA cookies describes at one run of I/O
 * addresses that meets req.  Each cookie's address plus cpu_off is physical
 * memory.  The memory need not start or end on a page boundary, but where
 * one cookie does not carry on from the one before, both have to meet the
 * break on a page boundary, as the cookies of one buffer do.  The address
 * returned has the first cookie's offset in its page, so an alignment
 * beyond a page can only be met for a page aligned buffer.
 *
 * Blocks unless prot has SMMU_PROT_NOSLEEP.  Returns ENOSPC when the arena
 * has no address that fits and EAGAIN when the domain is at one of its
 * limits.
 */
int
smmu_dom_map_cookies(smmu_domain_t *dom, const ddi_dma_cookie_t *cookies,
    uint_t ncookies, uint64_t cpu_off, smmu_prot_t prot,
    const smmu_iova_req_t *req, uint64_t *iovap)
{
	const smmu_span_t *hi = &dom->sd_span[dom->sd_nspans - 1];
	uint64_t align = SMMU_PT_PAGESIZE, nocross = 0;
	uint64_t minaddr = dom->sd_span[0].ss_base;
	uint64_t maxaddr = hi->ss_base + hi->ss_len;
	uint64_t size, guard, off, len = 0, done = 0;
	uint64_t run_pa = 0, run_len = 0, prev_end = 0;
	smmu_map_t *m;
	void *va = NULL;
	int err;

	if (ncookies == 0 || (prot & ~(SMMU_PROT_READ | SMMU_PROT_WRITE |
	    SMMU_PROT_DEVICE | SMMU_PROT_NOSLEEP))) {
		return (EINVAL);
	}

	for (uint_t i = 0; i < ncookies; i++) {
		uint64_t pa = cookies[i].dmac_laddress + cpu_off;
		uint64_t clen = cookies[i].dmac_size;

		if (clen == 0 || clen > SMMU_DOM_MAXBIND - len ||
		    clen > UINT64_MAX - pa || (i != 0 && pa != prev_end &&
		    ((pa | prev_end) & SMMU_PT_PAGEMASK) != 0)) {
			return (EINVAL);
		}
		prev_end = pa + clen;
		len += clen;
	}
	off = (cookies[0].dmac_laddress + cpu_off) & SMMU_PT_PAGEMASK;
	size = P2ROUNDUP(off + len, SMMU_PT_PAGESIZE);

	/*
	 * The page after a mapping stays allocated and unmapped, so that a
	 * device that runs off the end faults.  A mapping of one page does
	 * without, as the page would double what it takes.
	 */
	guard = (size == SMMU_PT_PAGESIZE) ? 0 : SMMU_PT_PAGESIZE;

	if (req != NULL) {
		if (req->sir_align != 0)
			align = MAX(req->sir_align, SMMU_PT_PAGESIZE);
		nocross = req->sir_nocross;

		/*
		 * vmem_xalloc() requires nocross to be at least the size and
		 * the alignment.  The guard page counts towards the size.
		 */
		if (!ISP2(align) || !ISP2(nocross) ||
		    (align > SMMU_PT_PAGESIZE && off != 0) ||
		    (nocross != 0 && (nocross < align ||
		    nocross < size + guard)) ||
		    (req->sir_maxaddr != 0 &&
		    req->sir_maxaddr < req->sir_minaddr)) {
			return (EINVAL);
		}

		/* The guard page may lie beyond sir_maxaddr. */
		minaddr = MAX(minaddr, req->sir_minaddr);
		if (req->sir_maxaddr != 0 &&
		    req->sir_maxaddr < maxaddr - 1 - guard) {
			maxaddr = req->sir_maxaddr + 1 + guard;
		}
		if (maxaddr <= minaddr || maxaddr - minaddr < size + guard)
			return (ENOSPC);
	}

	if ((err = smmu_dom_hold(dom)) != 0)
		return (err);

	if (!(prot & SMMU_PROT_NOSLEEP))
		smmu_pt_reserve(&dom->sd_pt);

	if ((m = kmem_zalloc(sizeof (*m), KM_NOSLEEP)) == NULL) {
		smmu_dom_rele(dom);
		return (ENOMEM);
	}

	/* The highest range first, if the mapping can be there. */
	if (dom->sd_nspans > 1 && maxaddr > hi->ss_base &&
	    maxaddr - MAX(minaddr, hi->ss_base) >= size + guard) {
		va = vmem_xalloc(dom->sd_arena, size + guard, align, 0,
		    nocross, (void *)MAX(minaddr, hi->ss_base),
		    (void *)maxaddr, VM_NOSLEEP);
	}
	if (va == NULL) {
		va = vmem_xalloc(dom->sd_arena, size + guard, align, 0,
		    nocross, (void *)minaddr, (void *)maxaddr, VM_NOSLEEP);
	}
	if (va == NULL) {
		kmem_free(m, sizeof (*m));
		smmu_dom_rele(dom);
		return (ENOSPC);
	}
	m->sm_iova = (uint64_t)va;
	m->sm_len = size;
	m->sm_off = off;
	m->sm_reqlen = len;
	m->sm_guard = guard;

	mutex_enter(&dom->sd_lock);
	if (dom->sd_nmaps >= dom->sd_maxmaps ||
	    dom->sd_mapped + size > dom->sd_maxbytes) {
		err = EAGAIN;
	}
	/* Cookies that carry on from one another are mapped as one run. */
	for (uint_t i = 0; i <= ncookies && err == 0; i++) {
		uint64_t pa = 0, rlen;

		if (i < ncookies) {
			pa = cookies[i].dmac_laddress + cpu_off;
			if (run_len == 0)
				run_pa = pa;
			if (pa == run_pa + run_len) {
				run_len += cookies[i].dmac_size;
				continue;
			}
		}

		rlen = P2ROUNDUP((run_pa & SMMU_PT_PAGEMASK) + run_len,
		    SMMU_PT_PAGESIZE);
		if ((err = smmu_pt_map(&dom->sd_pt, m->sm_iova + done,
		    run_pa & ~SMMU_PT_PAGEMASK, rlen, prot)) == 0) {
			done += rlen;
		}
		if (i < ncookies) {
			run_pa = pa;
			run_len = cookies[i].dmac_size;
		}
	}
	if (err == 0) {
		avl_add(&dom->sd_maps, m);
		dom->sd_nmaps++;
		dom->sd_nbinds++;
		dom->sd_mapped += size;
		dom->sd_peak = MAX(dom->sd_peak, dom->sd_mapped);
	} else if (done != 0) {
		VERIFY0(smmu_pt_unmap(&dom->sd_pt, m->sm_iova, done));
	}
	mutex_exit(&dom->sd_lock);

	/*
	 * The part of a failed mapping that was in the tables for a moment
	 * is forgotten like any other before its address is reused.  If
	 * that fails, the mapping goes on the books as one whose unmap
	 * failed, and EIO tells the caller that the stream cannot be
	 * trusted any more.
	 */
	if (err == 0) {
		*iovap = m->sm_iova + off;
	} else if (done == 0 || smmu_dom_invalidate(dom, m->sm_iova,
	    done / SMMU_PT_PAGESIZE, 0) == 0) {
		vmem_xfree(dom->sd_arena, va, size + guard);
		kmem_free(m, sizeof (*m));
	} else {
		m->sm_unmapped = B_TRUE;
		mutex_enter(&dom->sd_lock);
		avl_add(&dom->sd_maps, m);
		dom->sd_nmaps++;
		dom->sd_mapped += size;
		mutex_exit(&dom->sd_lock);
		err = EIO;
	}

	smmu_dom_rele(dom);
	return (err);
}

int
smmu_dom_map(smmu_domain_t *dom, uint64_t pa, uint64_t len, smmu_prot_t prot,
    const smmu_iova_req_t *req, uint64_t *iovap)
{
	const ddi_dma_cookie_t cookie = {
		.dmac_laddress = pa,
		.dmac_size = len
	};

	return (smmu_dom_map_cookies(dom, &cookie, 1, 0, prot, req, iovap));
}

/*
 * Undo one mapping: iova and len must be the address that was returned and
 * the length that was mapped; EINVAL if they are not.  Blocks only if sleep
 * is set.  If the SMMU, or a device with ATS on, cannot be told to forget
 * the mapping, EIO is returned; the mapping stays on the domain's books,
 * its I/O address is never used again, and the caller must keep the memory.
 */
int
smmu_dom_unmap(smmu_domain_t *dom, uint64_t iova, uint64_t len,
    boolean_t sleep)
{
	smmu_map_t key, *m;
	int err;

	key.sm_iova = iova & ~SMMU_PT_PAGEMASK;

	if ((err = smmu_dom_hold(dom)) != 0)
		return (err);

	if (sleep)
		smmu_pt_reserve(&dom->sd_pt);

	mutex_enter(&dom->sd_lock);
	m = avl_find(&dom->sd_maps, &key, NULL);
	if (m == NULL || m->sm_unmapped || m->sm_reqlen != len ||
	    m->sm_off != (iova & SMMU_PT_PAGEMASK)) {
		mutex_exit(&dom->sd_lock);
		smmu_dom_rele(dom);
		return (EINVAL);
	}

	VERIFY0(smmu_pt_unmap(&dom->sd_pt, m->sm_iova, m->sm_len));
	m->sm_unmapped = B_TRUE;
	mutex_exit(&dom->sd_lock);

	if (smmu_dom_invalidate(dom, m->sm_iova,
	    m->sm_len / SMMU_PT_PAGESIZE, sleep ? SMMU_CMDF_SLEEP : 0) != 0) {
		smmu_dom_rele(dom);
		return (EIO);
	}

	mutex_enter(&dom->sd_lock);
	avl_remove(&dom->sd_maps, m);
	dom->sd_nmaps--;
	dom->sd_nunbinds++;
	dom->sd_mapped -= m->sm_len;
	mutex_exit(&dom->sd_lock);

	vmem_xfree(dom->sd_arena, (void *)m->sm_iova, m->sm_len + m->sm_guard);
	kmem_free(m, sizeof (*m));
	smmu_dom_rele(dom);
	return (0);
}
