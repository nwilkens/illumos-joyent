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
 * Copyright 2026 Nick Wilkens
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
 * The last StreamID of an IORT range that this SMMU can express, or B_FALSE
 * if none of the range can be.
 */
static boolean_t
smmu_stream_clamp(smmu_t *sc, const acpidev_iort_stream_t *st, uint32_t *lastp)
{
	uint32_t max = (sc->smmu_sid_bits >= 32) ? UINT32_MAX :
	    (1U << sc->smmu_sid_bits) - 1;

	if (st->ais_sid_first > max)
		return (B_FALSE);

	*lastp = MIN(st->ais_sid_last, max);
	return (B_TRUE);
}

boolean_t
smmu_sid_mapped(smmu_t *sc, uint32_t sid)
{
	const acpidev_iort_stream_t *st;
	uint32_t last;

	for (st = sc->smmu_iort->aiu_streams; st != NULL; st = st->ais_next) {
		if (smmu_stream_clamp(sc, st, &last) &&
		    sid >= st->ais_sid_first && sid <= last) {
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
	uint64_t w1 = SMMU_STE1_EATS_ABORT;

	w0 |= (state == SMMU_STREAM_BYPASS) ? SMMU_STE0_CONFIG_BYPASS :
	    SMMU_STE0_CONFIG_ABORT;

	/* SHCFG is reserved, and incoming is used, without ATTR_TYPES_OVR. */
	if (sc->smmu_idr1 & SMMU_IDR1_ATTR_TYPES_OVR)
		w1 |= SMMU_STE1_SHCFG_INCOMING;

	ste[1] = w1;
	for (uint_t i = 2; i < SMMU_STE_WORDS; i++)
		ste[i] = 0;
	membar_producer();
	ste[0] = w0;
	membar_producer();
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
	const acpidev_iort_stream_t *st;
	uint32_t last;
	int err;

	for (st = sc->smmu_iort->aiu_streams; st != NULL; st = st->ais_next) {
		if (!smmu_stream_clamp(sc, st, &last))
			continue;

		for (uint64_t sid = st->ais_sid_first; sid <= last; sid++) {
			volatile uint64_t *ste;

			if ((sc->smmu_flags & SMMU_F_STRTAB_2LVL) &&
			    (err = smmu_l2_alloc(sc,
			    sid >> SMMU_STRTAB_SPLIT)) != 0) {
				return (err);
			}

			ste = smmu_ste(sc, sid);
			VERIFY3P(ste, !=, NULL);
			if ((ste[0] & SMMU_STE0_VALID) == 0)
				sc->smmu_nbypass++;
			smmu_ste_write(sc, ste, SMMU_STREAM_BYPASS);
		}
	}

	return (0);
}

/*
 * Allocate a stream table that covers the StreamIDs the IORT routes to this
 * SMMU and give each of them a bypass entry.  Every other entry is left
 * invalid.
 */
int
smmu_strtab_alloc(smmu_t *sc)
{
	const acpidev_iort_stream_t *st;
	uint32_t maxsid = 0, last;
	uint64_t nsids = 0;
	size_t size;
	uint_t bits;
	int err;

	for (st = sc->smmu_iort->aiu_streams; st != NULL; st = st->ais_next) {
		if (!smmu_stream_clamp(sc, st, &last)) {
			dev_err(sc->smmu_dip, CE_WARN, "streams 0x%x-0x%x "
			    "are beyond the %u StreamID bits of this SMMU",
			    st->ais_sid_first, st->ais_sid_last,
			    sc->smmu_sid_bits);
			continue;
		}
		maxsid = MAX(maxsid, last);
		nsids += (uint64_t)last - st->ais_sid_first + 1;
	}

	/* Ranges that overlap count twice; this bounds the work as well. */
	if (nsids > SMMU_STRTAB_MAXSTREAMS) {
		dev_err(sc->smmu_dip, CE_WARN, "the IORT routes %" PRIu64
		    " stream IDs to this SMMU; at most %" PRIu64 " are "
		    "supported", nsids, (uint64_t)SMMU_STRTAB_MAXSTREAMS);
		return (ENOTSUP);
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
		return (err);
	}

	if (sc->smmu_flags & SMMU_F_STRTAB_2LVL) {
		sc->smmu_l2 = kmem_zalloc(sc->smmu_nl2 * sizeof (smmu_dma_t),
		    KM_SLEEP);
	}

	if ((err = smmu_strtab_populate(sc)) != 0)
		smmu_strtab_free(sc);

	return (err);

toobig:
	dev_err(sc->smmu_dip, CE_WARN, "a stream table for %u StreamID bits "
	    "is not supported", bits);
	return (ENOTSUP);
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
	if (sc->smmu_failed) {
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
	else
		*statep = SMMU_STREAM_ABORT;

	return (0);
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
	if (sc->smmu_failed) {
		mutex_exit(&sc->smmu_strtab_lock);
		return (EIO);
	}
	if ((ste = smmu_ste(sc, sid)) == NULL) {
		mutex_exit(&sc->smmu_strtab_lock);
		return (EINVAL);
	}

	smmu_ste_write(sc, ste, state);
	if (smmu_cmdq_issue(sc, SMMU_CMD_CFGI_STE | SMMU_CMD_CFGI_0_SID(sid),
	    SMMU_CMD_CFGI_1_LEAF) != 0) {
		sc->smmu_failed = B_TRUE;
		err = EIO;
	}
	mutex_exit(&sc->smmu_strtab_lock);

	return (err);
}
