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
 * SMMUv3 command queue.
 *
 * Every command has a position: the number of commands issued before it
 * since the SMMU was enabled.  smmu_cmdq_issued and smmu_cmdq_done count
 * the commands written and the commands the SMMU has consumed, so a thread
 * that waits for its batch can drop smmu_cmdq_lock while it sleeps, and an
 * error is charged to the waiting batch that holds the position it was
 * raised at.
 */

#include <sys/types.h>
#include <sys/atomic.h>
#include <sys/bitmap.h>
#include <sys/cmn_err.h>
#include <sys/ddi.h>
#include <sys/smmu_impl.h>
#include <sys/sunddi.h>
#include <sys/sysmacros.h>
#include <sys/time.h>

static void
smmu_cmdq_write(smmu_t *sc, uint32_t idx, const smmu_cmd_t *cmd)
{
	smmu_queue_t *q = &sc->smmu_cmdq;
	uint64_t *ent = (uint64_t *)(q->sq_dma.sd_va + idx * SMMU_CMD_SIZE);

	ASSERT3U(idx, <, SMMU_Q_NENT(q));
	ent[0] = cmd->scm_w[0];
	ent[1] = cmd->scm_w[1];
	smmu_sync_stores();
}

/*
 * The SMMU stops consuming commands when it raises CMDQ_ERR and resumes
 * when the error is acknowledged.  An illegal command is replaced with a
 * CMD_SYNC first, or the SMMU would stop at it again.  After
 * CERROR_ATC_INV_SYNC the SMMU repeats the CMD_SYNC it stopped at; the
 * invalidations that timed out are no longer pending.
 */
static void
smmu_cmdq_error(smmu_t *sc)
{
	static const smmu_cmd_t sync = {
		{ SMMU_CMD_SYNC | SMMU_CMD_SYNC_0_CS_NONE, 0 }
	};
	smmu_queue_t *q = &sc->smmu_cmdq;
	uint32_t gerrorn, cons, pending;

	ASSERT(MUTEX_HELD(&sc->smmu_cmdq_lock));

	mutex_enter(&sc->smmu_gerr_lock);
	if (sc->smmu_wedged) {
		mutex_exit(&sc->smmu_gerr_lock);
		return;
	}
	gerrorn = smmu_read32(sc, SMMU_GERRORN);
	if (((smmu_read32(sc, SMMU_GERROR) ^ gerrorn) &
	    SMMU_GERROR_CMDQ_ERR) == 0) {
		mutex_exit(&sc->smmu_gerr_lock);
		return;
	}

	cons = smmu_read32(sc, SMMU_CMDQ_CONS);
	pending = SMMU_Q_PTR(q, q->sq_prod - cons);
	sc->smmu_cmdq_errors++;

	if (pending <= sc->smmu_cmdq_issued - sc->smmu_cmdq_done &&
	    SMMU_CMDQ_CONS_ERR(cons) != SMMU_CMDQ_ERR_ABT) {
		uint64_t pos = sc->smmu_cmdq_issued - pending;

		for (smmu_batch_t *b = list_head(&sc->smmu_cmdq_batches);
		    b != NULL; b = list_next(&sc->smmu_cmdq_batches, b)) {
			if (pos >= b->sb_start && pos < b->sb_end)
				b->sb_err = SMMU_CMDQ_CONS_ERR(cons);
		}
	}

	if (SMMU_CMDQ_CONS_ERR(cons) == SMMU_CMDQ_ERR_ILL)
		smmu_cmdq_write(sc, SMMU_Q_IDX(q, cons), &sync);
	smmu_write32(sc, SMMU_GERRORN, gerrorn ^ SMMU_GERROR_CMDQ_ERR);
	mutex_exit(&sc->smmu_gerr_lock);

	dev_err(sc->smmu_dip, CE_WARN, "command queue error %u at index %u",
	    SMMU_CMDQ_CONS_ERR(cons), SMMU_Q_IDX(q, cons));
}

/*
 * Bring smmu_cmdq_done up to date.  Returns EIO if CONS is somewhere the
 * SMMU cannot have reached.
 */
static int
smmu_cmdq_poll(smmu_t *sc)
{
	smmu_queue_t *q = &sc->smmu_cmdq;
	uint32_t pending;

	ASSERT(MUTEX_HELD(&sc->smmu_cmdq_lock));

	smmu_cmdq_error(sc);

	pending = SMMU_Q_PTR(q, q->sq_prod - smmu_read32(sc, SMMU_CMDQ_CONS));
	if (pending > sc->smmu_cmdq_issued - sc->smmu_cmdq_done)
		return (EIO);

	sc->smmu_cmdq_done = sc->smmu_cmdq_issued - pending;
	return (0);
}

/*
 * A command can be queued behind an ATS invalidation that its device is
 * slow to complete.
 */
static uint64_t
smmu_cmdq_timeout(smmu_t *sc)
{
	return (sc->smmu_cmdq_done < sc->smmu_cmdq_atc_end ?
	    SMMU_ATC_TIMEOUT_US : SMMU_TIMEOUT_US);
}

static int
smmu_cmdq_enqueue(smmu_t *sc, const smmu_cmd_t *cmd)
{
	smmu_queue_t *q = &sc->smmu_cmdq;
	int err;

	for (uint_t us = 0; ; us += SMMU_POLL_US) {
		if ((err = smmu_cmdq_poll(sc)) != 0)
			return (err);
		if (sc->smmu_cmdq_issued - sc->smmu_cmdq_done <
		    SMMU_Q_NENT(q)) {
			break;
		}
		if (us >= SMMU_TIMEOUT_US) {
			return (sc->smmu_cmdq_done < sc->smmu_cmdq_atc_end ?
			    ETIMEDOUT : EIO);
		}
		drv_usecwait(SMMU_POLL_US);
	}

	smmu_cmdq_write(sc, SMMU_Q_IDX(q, q->sq_prod), cmd);
	q->sq_prod = SMMU_Q_PTR(q, q->sq_prod + 1);
	sc->smmu_cmdq_issued++;
	smmu_write32(sc, SMMU_CMDQ_PROD, q->sq_prod);

	return (0);
}

/*
 * Issue commands followed by a CMD_SYNC and wait for all of them.
 *
 * With SMMU_CMDF_SLEEP the wait sleeps and the caller must be able to
 * block; otherwise it spins.  smmu_cmdq_lock is not held between polls
 * either way.  SMMU_CMDF_ATC allows for the time an ATS invalidation may
 * take when the caller sleeps; a caller that cannot sleep gets the ordinary
 * bound, and an invalidation that is still outstanding then counts as
 * failed.
 *
 * Returns ETIMEDOUT if an ATS invalidation in this batch was not completed
 * by its device, or if the batch was still waiting behind someone else's
 * when the caller's time ran out, and EINVAL if the SMMU rejected one of
 * its commands; the SMMU carries on in these cases.  Returns EIO, after
 * marking the SMMU failed, if the queue itself has stopped.  After any
 * error the caller cannot assume that its commands took effect.
 */
int
smmu_cmdq_submit(smmu_t *sc, const smmu_cmd_t *cmds, uint_t ncmds,
    smmu_cmd_flags_t flags)
{
	static const smmu_cmd_t sync = {
		{ SMMU_CMD_SYNC | SMMU_CMD_SYNC_0_CS_NONE, 0 }
	};
	smmu_batch_t batch = { .sb_end = UINT64_MAX };
	uint64_t waited = 0;
	boolean_t stopped;
	int err = 0;

	mutex_enter(&sc->smmu_cmdq_lock);

	mutex_enter(&sc->smmu_gerr_lock);
	stopped = sc->smmu_wedged || sc->smmu_quiesced;
	mutex_exit(&sc->smmu_gerr_lock);
	if (stopped) {
		mutex_exit(&sc->smmu_cmdq_lock);
		return (EIO);
	}

	batch.sb_start = sc->smmu_cmdq_issued;
	list_insert_tail(&sc->smmu_cmdq_batches, &batch);

	for (uint_t i = 0; i < ncmds && err == 0; i++)
		err = smmu_cmdq_enqueue(sc, &cmds[i]);
	if (err == 0)
		err = smmu_cmdq_enqueue(sc, &sync);
	batch.sb_end = sc->smmu_cmdq_issued;
	if (flags & SMMU_CMDF_ATC)
		sc->smmu_cmdq_atc_end = batch.sb_end;

	while (err == 0) {
		if ((err = smmu_cmdq_poll(sc)) != 0 ||
		    sc->smmu_cmdq_done >= batch.sb_end) {
			break;
		}
		if (waited >= ((flags & SMMU_CMDF_SLEEP) ?
		    smmu_cmdq_timeout(sc) : SMMU_TIMEOUT_US)) {
			err = (sc->smmu_cmdq_done < sc->smmu_cmdq_atc_end) ?
			    ETIMEDOUT : EIO;
			break;
		}

		/* Other threads can use the queue while this one waits. */
		mutex_exit(&sc->smmu_cmdq_lock);
		if (flags & SMMU_CMDF_SLEEP) {
			delay(1);
			waited += drv_hztousec(1);
		} else {
			drv_usecwait(SMMU_POLL_US);
			waited += SMMU_POLL_US;
		}
		mutex_enter(&sc->smmu_cmdq_lock);
	}

	list_remove(&sc->smmu_cmdq_batches, &batch);
	if (err == EIO) {
		smmu_set_failed(sc);
	} else if (err == 0 && batch.sb_err != SMMU_CMDQ_ERR_NONE) {
		err = (batch.sb_err == SMMU_CMDQ_ERR_ATC_INV_SYNC) ?
		    ETIMEDOUT : EINVAL;
	}
	mutex_exit(&sc->smmu_cmdq_lock);

	if (err != 0) {
		dev_err(sc->smmu_dip, CE_WARN, "command 0x%x failed: error %d",
		    ncmds == 0 ? SMMU_CMD_SYNC :
		    (uint_t)(cmds[0].scm_w[0] & 0xff), err);
	}

	return (err);
}

int
smmu_cmdq_issue(smmu_t *sc, uint64_t w0, uint64_t w1)
{
	const smmu_cmd_t cmd = { { w0, w1 } };

	return (smmu_cmdq_submit(sc, &cmd, 1, 0));
}

/*
 * Commands that invalidate the cached translations of npages 4KB pages
 * from iova in an ASID.  Returns the number of commands written to cmds,
 * which has room for SMMU_TLBI_MAXCMDS.
 */
uint_t
smmu_cmd_tlbi(smmu_t *sc, uint16_t asid, uint64_t iova, uint64_t npages,
    smmu_cmd_t *cmds)
{
	uint_t n = 0;

	if (!(sc->smmu_idr3 & SMMU_IDR3_RIL)) {
		if (npages > SMMU_TLBI_MAXCMDS) {
			cmds[0].scm_w[0] = SMMU_CMD_TLBI_NH_ASID |
			    SMMU_CMD_TLBI_0_ASID(asid);
			cmds[0].scm_w[1] = 0;
			return (1);
		}

		for (; n < npages; n++) {
			cmds[n].scm_w[0] = SMMU_CMD_TLBI_NH_VA |
			    SMMU_CMD_TLBI_0_ASID(asid);
			cmds[n].scm_w[1] = SMMU_CMD_TLBI_1_LEAF |
			    ((iova + ((uint64_t)n << 12)) &
			    SMMU_CMD_TLBI_1_ADDR);
		}
		return (n);
	}

	/*
	 * Each command covers (NUM + 1) << SCALE pages (IHI 0070, 4.4.1).
	 * One page is the plain form: TG with NUM, SCALE and TTL all zero
	 * is reserved.
	 */
	while (npages != 0 && n < SMMU_TLBI_MAXCMDS) {
		uint_t scale = MIN(lowbit(npages) - 1, 31);
		uint64_t num = MIN(npages >> scale, 32);

		cmds[n].scm_w[0] = SMMU_CMD_TLBI_NH_VA |
		    SMMU_CMD_TLBI_0_ASID(asid) |
		    SMMU_CMD_TLBI_0_NUM(num - 1) |
		    SMMU_CMD_TLBI_0_SCALE(scale);
		cmds[n].scm_w[1] = SMMU_CMD_TLBI_1_LEAF |
		    (iova & SMMU_CMD_TLBI_1_ADDR);
		if (num != 1 || scale != 0)
			cmds[n].scm_w[1] |= SMMU_CMD_TLBI_1_TG_4K;
		n++;

		iova += (num << scale) << 12;
		npages -= num << scale;
	}

	if (npages != 0) {
		cmds[0].scm_w[0] = SMMU_CMD_TLBI_NH_ASID |
		    SMMU_CMD_TLBI_0_ASID(asid);
		cmds[0].scm_w[1] = 0;
		return (1);
	}

	return (n);
}
