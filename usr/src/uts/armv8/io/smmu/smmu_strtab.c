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
 * SMMUv3 stream table.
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

#define	SMMU_L2_NENT		(1U << SMMU_STRTAB_SPLIT)
#define	SMMU_L2_SIZE		(SMMU_L2_NENT * SMMU_STE_SIZE)

/*
 * Build the sorted, merged list of the StreamID ranges that the IORT routes
 * to this SMMU, clipped to the StreamIDs the SMMU can express.
 */
static void
smmu_ranges_init(smmu_t *sc)
{
	const acpidev_iort_stream_t *st;
	uint32_t max = (sc->smmu_sid_bits >= 32) ? UINT32_MAX :
	    (1U << sc->smmu_sid_bits) - 1;
	smmu_range_t *r;
	uint_t nstreams = 0, n = 0, m = 0;

	for (st = sc->smmu_iort->aiu_streams; st != NULL; st = st->ais_next)
		nstreams++;
	if (nstreams == 0)
		return;

	r = kmem_zalloc(nstreams * sizeof (*r), KM_SLEEP);
	for (st = sc->smmu_iort->aiu_streams; st != NULL; st = st->ais_next) {
		uint_t i;

		if (st->ais_sid_first > max) {
			dev_err(sc->smmu_dip, CE_WARN, "streams 0x%x-0x%x "
			    "are beyond the %u StreamID bits of this SMMU",
			    st->ais_sid_first, st->ais_sid_last,
			    sc->smmu_sid_bits);
			continue;
		}

		for (i = n; i > 0 && r[i - 1].sr_first > st->ais_sid_first; i--)
			r[i] = r[i - 1];
		r[i].sr_first = st->ais_sid_first;
		r[i].sr_last = MIN(st->ais_sid_last, max);
		n++;
	}

	for (uint_t i = 1; i < n; i++) {
		if (r[i].sr_first <= r[m].sr_last ||
		    r[i].sr_first - r[m].sr_last == 1) {
			r[m].sr_last = MAX(r[m].sr_last, r[i].sr_last);
		} else {
			r[++m] = r[i];
		}
	}

	if (n != 0) {
		sc->smmu_nranges = m + 1;
		sc->smmu_ranges = kmem_alloc(sc->smmu_nranges * sizeof (*r),
		    KM_SLEEP);
		bcopy(r, sc->smmu_ranges, sc->smmu_nranges * sizeof (*r));
	}
	kmem_free(r, nstreams * sizeof (*r));
}

boolean_t
smmu_sid_mapped(smmu_t *sc, uint32_t sid)
{
	for (uint_t i = 0; i < sc->smmu_nranges; i++) {
		if (sid >= sc->smmu_ranges[i].sr_first &&
		    sid <= sc->smmu_ranges[i].sr_last) {
			return (B_TRUE);
		}
	}

	return (B_FALSE);
}

static volatile uint64_t *
smmu_ste(smmu_t *sc, uint32_t sid)
{
	caddr_t va;

	if (sid >> sc->smmu_strtab_log2 != 0)
		return (NULL);

	if (sc->smmu_flags & SMMU_F_STRTAB_2LVL) {
		if ((va = sc->smmu_l2[sid >> SMMU_STRTAB_SPLIT].sd_va) == NULL)
			return (NULL);
		sid &= SMMU_L2_NENT - 1;
	} else {
		va = sc->smmu_strtab.sd_va;
	}

	return ((volatile uint64_t *)(va + (size_t)sid * SMMU_STE_SIZE));
}

/*
 * Word 0 holds the valid bit and the configuration, and is written last so
 * that the SMMU never sees a valid entry that is only partly written.
 */
static void
smmu_ste_write(smmu_t *sc, volatile uint64_t *ste, smmu_stream_state_t state)
{
	uint64_t w0 = SMMU_STE0_VALID;

	w0 |= (state == SMMU_STREAM_BYPASS) ? SMMU_STE0_CONFIG_BYPASS :
	    SMMU_STE0_CONFIG_ABORT;

	ste[1] = sc->smmu_ste1;
	for (uint_t i = 2; i < SMMU_STE_WORDS; i++)
		ste[i] = 0;
	smmu_sync_stores();
	ste[0] = w0;
	smmu_sync_stores();
}

static int
smmu_l2_alloc(smmu_t *sc, uint32_t idx)
{
	smmu_dma_t *l2 = &sc->smmu_l2[idx];
	volatile uint64_t *l1 = (volatile uint64_t *)sc->smmu_strtab.sd_va;
	int err;

	if (l2->sd_va != NULL)
		return (0);

	if (sc->smmu_nl2_alloc >= SMMU_STRTAB_MAXL2) {
		dev_err(sc->smmu_dip, CE_WARN, "the IORT streams need more "
		    "than %u second-level stream tables", SMMU_STRTAB_MAXL2);
		return (ENOTSUP);
	}

	if ((err = smmu_dma_alloc(sc, SMMU_L2_SIZE, SMMU_L2_SIZE, l2)) != 0)
		return (err);
	sc->smmu_nl2_alloc++;

	l1[idx] = (l2->sd_pa & SMMU_L1STD_L2PTR) |
	    SMMU_L1STD_SPAN(SMMU_STRTAB_SPLIT + 1);
	return (0);
}

static int
smmu_strtab_populate(smmu_t *sc)
{
	int err;

	for (uint_t i = 0; i < sc->smmu_nranges; i++) {
		const smmu_range_t *r = &sc->smmu_ranges[i];

		for (uint64_t sid = r->sr_first; sid <= r->sr_last; sid++) {
			volatile uint64_t *ste;

			if ((sc->smmu_flags & SMMU_F_STRTAB_2LVL) &&
			    (err = smmu_l2_alloc(sc,
			    sid >> SMMU_STRTAB_SPLIT)) != 0) {
				return (err);
			}

			ste = smmu_ste(sc, sid);
			VERIFY3P(ste, !=, NULL);

			/*
			 * A stream that is to be translated never has a
			 * bypass entry: it aborts until its domain is ready.
			 */
			if (smmu_dev_sid_selected(sc, sid)) {
				smmu_ste_write(sc, ste, SMMU_STREAM_ABORT);
			} else {
				smmu_ste_write(sc, ste, SMMU_STREAM_BYPASS);
				sc->smmu_nbypass++;
			}
		}
	}

	return (0);
}

/*
 * Allocate a stream table that covers the StreamIDs the IORT routes to this
 * SMMU and give each of them a bypass entry, or an abort entry if it is to
 * be translated.  Every other entry is left invalid.
 */
int
smmu_strtab_alloc(smmu_t *sc)
{
	uint32_t maxsid = 0;
	uint64_t nsids = 0;
	size_t size;
	uint_t bits;
	int err;

	smmu_ranges_init(sc);

	for (uint_t i = 0; i < sc->smmu_nranges; i++) {
		const smmu_range_t *r = &sc->smmu_ranges[i];

		maxsid = r->sr_last;
		nsids += (uint64_t)r->sr_last - r->sr_first + 1;
	}

	if (nsids > SMMU_STRTAB_MAXSTREAMS) {
		dev_err(sc->smmu_dip, CE_WARN, "the IORT routes %" PRIu64
		    " stream IDs to this SMMU; at most %" PRIu64 " are "
		    "supported", nsids, (uint64_t)SMMU_STRTAB_MAXSTREAMS);
		err = ENOTSUP;
		goto fail;
	}

	bits = MAX(highbit(maxsid), 1);

	if (SMMU_IDR0_ST_LEVEL(sc->smmu_idr0) == SMMU_IDR0_ST_LEVEL_2 &&
	    bits > SMMU_STRTAB_SPLIT) {
		if (bits > SMMU_STRTAB_2LVL_MAXBITS)
			goto toobig;
		sc->smmu_flags |= SMMU_F_STRTAB_2LVL;
		sc->smmu_nl2 = 1U << (bits - SMMU_STRTAB_SPLIT);
		size = sc->smmu_nl2 * SMMU_L1STD_SIZE;
	} else {
		if (bits > SMMU_STRTAB_LINEAR_MAXBITS)
			goto toobig;
		size = SMMU_STE_SIZE << bits;
	}

	sc->smmu_strtab_log2 = bits;
	if ((err = smmu_dma_alloc(sc, size, MAX(size, 64),
	    &sc->smmu_strtab)) != 0) {
		goto fail;
	}

	if (sc->smmu_flags & SMMU_F_STRTAB_2LVL) {
		sc->smmu_l2 = kmem_zalloc(sc->smmu_nl2 * sizeof (smmu_dma_t),
		    KM_SLEEP);
	}

	if ((err = smmu_strtab_populate(sc)) == 0)
		return (0);
	goto fail;

toobig:
	dev_err(sc->smmu_dip, CE_WARN, "a stream table for %u StreamID bits "
	    "is not supported", bits);
	err = ENOTSUP;
fail:
	smmu_strtab_free(sc);
	return (err);
}

void
smmu_strtab_free(smmu_t *sc)
{
	if (sc->smmu_l2 != NULL) {
		for (uint32_t i = 0; i < sc->smmu_nl2; i++)
			smmu_dma_free(&sc->smmu_l2[i]);
		kmem_free(sc->smmu_l2, sc->smmu_nl2 * sizeof (smmu_dma_t));
		sc->smmu_l2 = NULL;
	}

	if (sc->smmu_ranges != NULL) {
		kmem_free(sc->smmu_ranges,
		    sc->smmu_nranges * sizeof (smmu_range_t));
		sc->smmu_ranges = NULL;
		sc->smmu_nranges = 0;
	}

	smmu_dma_free(&sc->smmu_strtab);
	sc->smmu_flags &= ~SMMU_F_STRTAB_2LVL;
	sc->smmu_nl2_alloc = 0;
	sc->smmu_nbypass = 0;
}

int
smmu_stream_get(smmu_t *sc, uint32_t sid, smmu_stream_state_t *statep)
{
	volatile uint64_t *ste;
	uint64_t w0 = 0;

	if (!(sc->smmu_flags & SMMU_F_ENABLED))
		return (ENXIO);

	mutex_enter(&sc->smmu_strtab_lock);
	if (smmu_has_failed(sc)) {
		mutex_exit(&sc->smmu_strtab_lock);
		return (EIO);
	}
	if ((ste = smmu_ste(sc, sid)) != NULL)
		w0 = ste[0];
	mutex_exit(&sc->smmu_strtab_lock);

	if ((w0 & SMMU_STE0_VALID) == 0)
		*statep = SMMU_STREAM_INVALID;
	else if ((w0 & SMMU_STE0_CONFIG) == SMMU_STE0_CONFIG_BYPASS)
		*statep = SMMU_STREAM_BYPASS;
	else if ((w0 & SMMU_STE0_CONFIG) == SMMU_STE0_CONFIG_S1_TRANS)
		*statep = SMMU_STREAM_TRANSLATE;
	else
		*statep = SMMU_STREAM_ABORT;

	return (0);
}

static int
smmu_attach_cmp(const void *a, const void *b)
{
	const smmu_attach_t *aa = a, *ab = b;

	if (aa->sa_sid < ab->sa_sid)
		return (-1);
	return (aa->sa_sid > ab->sa_sid);
}

void
smmu_strtab_init(smmu_t *sc)
{
	mutex_init(&sc->smmu_strtab_lock, NULL, MUTEX_DRIVER, NULL);
	avl_create(&sc->smmu_attached, smmu_attach_cmp, sizeof (smmu_attach_t),
	    offsetof(smmu_attach_t, sa_node));
}

static smmu_attach_t *
smmu_attach_find(smmu_t *sc, uint32_t sid)
{
	smmu_attach_t key = { .sa_sid = sid };

	ASSERT(MUTEX_HELD(&sc->smmu_strtab_lock));
	return (avl_find(&sc->smmu_attached, &key, NULL));
}

/*
 * The attachment of a stream, or NULL.  Attachments are never freed.
 */
smmu_attach_t *
smmu_stream_attached(smmu_t *sc, uint32_t sid)
{
	smmu_attach_t *sa;

	mutex_enter(&sc->smmu_strtab_lock);
	sa = smmu_attach_find(sc, sid);
	mutex_exit(&sc->smmu_strtab_lock);

	return (sa);
}

/*
 * Have the SMMU reload a stream table entry.  If this fails the SMMU may
 * be using the old entry or the new one.
 */
static int
smmu_ste_sync(smmu_t *sc, uint32_t sid)
{
	return (smmu_cmdq_issue(sc,
	    SMMU_CMD_CFGI_STE | SMMU_CMD_CFGI_0_SID(sid),
	    SMMU_CMD_CFGI_1_LEAF) != 0 ? EIO : 0);
}

/*
 * Only streams that the IORT routes to this SMMU can be changed.  If the
 * command that makes the SMMU reload the entry fails, the SMMU may still be
 * using the old configuration.  What it enforces is then unknown, and this
 * and smmu_stream_get() return EIO from then on.
 */
int
smmu_stream_set(smmu_t *sc, uint32_t sid, smmu_stream_state_t state)
{
	volatile uint64_t *ste;
	int err = 0;

	if (state != SMMU_STREAM_ABORT && state != SMMU_STREAM_BYPASS)
		return (EINVAL);

	if (!(sc->smmu_flags & SMMU_F_ENABLED))
		return (ENXIO);

	if (!smmu_sid_mapped(sc, sid))
		return (EINVAL);

	mutex_enter(&sc->smmu_strtab_lock);
	if (smmu_has_failed(sc)) {
		mutex_exit(&sc->smmu_strtab_lock);
		return (EIO);
	}
	if ((ste = smmu_ste(sc, sid)) == NULL) {
		mutex_exit(&sc->smmu_strtab_lock);
		return (EINVAL);
	}
	if (smmu_attach_find(sc, sid) != NULL ||
	    smmu_dev_sid_selected(sc, sid)) {
		mutex_exit(&sc->smmu_strtab_lock);
		return (EBUSY);
	}

	smmu_ste_write(sc, ste, state);
	err = smmu_ste_sync(sc, sid);
	mutex_exit(&sc->smmu_strtab_lock);

	if (err == 0) {
		dev_err(sc->smmu_dip, CE_NOTE, "stream 0x%x: %s", sid,
		    state == SMMU_STREAM_BYPASS ? "bypass" : "abort");
	}

	return (err);
}


/*
 * Make the stream abort, which is one store to a valid entry, and have the
 * SMMU reload the entry.
 */
static int
smmu_ste_abort(smmu_t *sc, uint32_t sid, volatile uint64_t *ste)
{
	ste[0] = SMMU_STE0_VALID | SMMU_STE0_CONFIG_ABORT;
	smmu_sync_stores();

	return (smmu_ste_sync(sc, sid));
}

/*
 * Record that a stream which was to be translated cannot be.  It has an
 * abort entry, from smmu_strtab_populate() or from here, and nothing ever
 * changes that: the record makes every later request for the stream fail.
 */
void
smmu_stream_fail(smmu_t *sc, uint32_t sid)
{
	volatile uint64_t *ste;
	smmu_attach_t *sa;

	sa = kmem_zalloc(sizeof (*sa), KM_SLEEP);
	sa->sa_sc = sc;
	sa->sa_sid = sid;
	sa->sa_quarantined = B_TRUE;

	mutex_enter(&sc->smmu_strtab_lock);
	if (smmu_attach_find(sc, sid) != NULL) {
		mutex_exit(&sc->smmu_strtab_lock);
		kmem_free(sa, sizeof (*sa));
		return;
	}
	if ((sc->smmu_flags & SMMU_F_ENABLED) && !smmu_has_failed(sc) &&
	    (ste = smmu_ste(sc, sid)) != NULL) {
		(void) smmu_ste_abort(sc, sid, ste);
	}
	avl_add(&sc->smmu_attached, sa);
	mutex_exit(&sc->smmu_strtab_lock);

	dev_err(sc->smmu_dip, CE_WARN, "stream 0x%x: not translated; it "
	    "aborts and its DMA handles cannot be allocated", sid);
}

/*
 * Stop a translated stream for good: no further binds, and an abort entry
 * if the SMMU still takes commands.  The attachment, its domain and
 * everything mapped in it are kept, because the device or the SMMU may
 * still hold translations.
 */
void
smmu_stream_quarantine(smmu_attach_t *sa)
{
	smmu_t *sc = sa->sa_sc;
	volatile uint64_t *ste;
	boolean_t first;
	int err = EIO;

	mutex_enter(&sc->smmu_strtab_lock);
	first = !sa->sa_quarantined;
	sa->sa_quarantined = B_TRUE;
	if (first && (ste = smmu_ste(sc, sa->sa_sid)) != NULL)
		err = smmu_ste_abort(sc, sa->sa_sid, ste);
	mutex_exit(&sc->smmu_strtab_lock);

	if (first) {
		uint64_t nmaps = 0;

		if (sa->sa_dom != NULL) {
			mutex_enter(&sa->sa_dom->sd_lock);
			nmaps = sa->sa_dom->sd_nmaps;
			mutex_exit(&sa->sa_dom->sd_lock);
		}
		dev_err(sc->smmu_dip, CE_WARN, "stream 0x%x: stopped with %"
		    PRIu64 " binds still mapped, whose handles stay bound%s",
		    sa->sa_sid, nmaps, err == 0 ? "; it aborts" :
		    "; the SMMU could not be told to abort it");
	}
}

/*
 * Translate a stream through a domain of this SMMU: stage 1 with the
 * domain's one context descriptor and faults terminated.  With ats the
 * SMMU answers the device's ATS translation requests and accepts its
 * translated transactions; turning ATS on in the device is the caller's
 * job, after this returns.
 *
 * The entry says abort, as it has since the SMMU was enabled, and in that
 * configuration the SMMU uses none of the other fields.  Those are written
 * and the SMMU made to reload the entry, and only then is word 0 stored, so
 * the SMMU never combines the new word 0 with old fields (IHI 0070,
 * 3.21.3).
 *
 * The attachment is permanent.  If the switch fails part way the stream is
 * quarantined, *sap is still set, and the domain has to be kept, since the
 * SMMU may already use it.
 */
int
smmu_stream_attach(smmu_t *sc, uint32_t sid, smmu_domain_t *dom,
    boolean_t ats, smmu_attach_t **sap)
{
	const smmu_cmd_t cmds[] = {
		{ { SMMU_CMD_CFGI_CD | SMMU_CMD_0_SID(sid),
		    SMMU_CMD_CFGI_1_LEAF } },
		{ { SMMU_CMD_CFGI_STE | SMMU_CMD_0_SID(sid),
		    SMMU_CMD_CFGI_1_LEAF } }
	};
	uint64_t w1 = SMMU_STE1_S1CIR_WBRA | SMMU_STE1_S1COR_WBRA |
	    SMMU_STE1_S1CSH_IS |
	    (ats ? SMMU_STE1_EATS_FULL : SMMU_STE1_EATS_ABORT);
	volatile uint64_t *ste;
	smmu_attach_t *sa;
	int err;

	if (!(sc->smmu_flags & SMMU_F_ENABLED))
		return (ENXIO);
	if (dom->sd_sc != sc || !smmu_sid_mapped(sc, sid))
		return (EINVAL);
	if (ats && !(sc->smmu_idr0 & SMMU_IDR0_ATS))
		return (ENOTSUP);

	/* Stalling is turned off where the SMMU would otherwise allow it. */
	if (SMMU_IDR0_STALL_MODEL(sc->smmu_idr0) == 0)
		w1 |= SMMU_STE1_S1STALLD;

	*sap = NULL;
	sa = kmem_zalloc(sizeof (*sa), KM_SLEEP);
	sa->sa_sc = sc;
	sa->sa_sid = sid;
	sa->sa_ats = ats;
	sa->sa_dom = dom;

	mutex_enter(&sc->smmu_strtab_lock);
	if (smmu_has_failed(sc)) {
		err = EIO;
	} else if ((ste = smmu_ste(sc, sid)) == NULL) {
		err = EINVAL;
	} else if (smmu_attach_find(sc, sid) != NULL ||
	    ste[0] != (SMMU_STE0_VALID | SMMU_STE0_CONFIG_ABORT)) {
		err = EBUSY;
	} else {
		err = smmu_dom_stream_hold(dom, sid, ats);
	}
	if (err != 0) {
		mutex_exit(&sc->smmu_strtab_lock);
		kmem_free(sa, sizeof (*sa));
		return (err);
	}

	avl_add(&sc->smmu_attached, sa);
	*sap = sa;

	ste[1] = w1;
	for (uint_t i = 2; i < SMMU_STE_WORDS; i++)
		ste[i] = 0;
	smmu_sync_stores();

	if ((err = smmu_ste_sync(sc, sid)) == 0) {
		ste[0] = SMMU_STE0_VALID | SMMU_STE0_CONFIG_S1_TRANS |
		    (dom->sd_cd.sd_pa & SMMU_STE0_S1CONTEXTPTR);
		smmu_sync_stores();

		/* The SMMU may or may not have taken the new entry. */
		if (smmu_cmdq_submit(sc, cmds, ARRAY_SIZE(cmds), 0) != 0) {
			ste[0] = SMMU_STE0_VALID | SMMU_STE0_CONFIG_ABORT;
			smmu_sync_stores();
			err = EIO;
		}
	}
	if (err != 0)
		sa->sa_quarantined = B_TRUE;
	mutex_exit(&sc->smmu_strtab_lock);

	if (err != 0) {
		dev_err(sc->smmu_dip, CE_WARN, "stream 0x%x: the switch to "
		    "stage 1 failed: error %d; stopped", sid, err);
		return (err);
	}

	dev_err(sc->smmu_dip, CE_NOTE, "stream 0x%x: stage 1 translation, "
	    "ASID %u%s", sid, dom->sd_asid,
	    ats ? ", ATS requests answered" : "");
	*sap = sa;
	return (0);
}
