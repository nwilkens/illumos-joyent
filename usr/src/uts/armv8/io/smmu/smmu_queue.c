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
 * SMMUv3 command queue, event queue and global error handling.
 */

#include <sys/types.h>
#include <sys/atomic.h>
#include <sys/cmn_err.h>
#include <sys/ddi.h>
#include <sys/smmu_impl.h>
#include <sys/sunddi.h>
#include <sys/sysmacros.h>
#include <sys/time.h>

static const struct {
	uint8_t		se_type;
	const char	*se_name;
} smmu_events[] = {
	{ SMMU_EVT_F_UUT,		"F_UUT" },
	{ SMMU_EVT_C_BAD_STREAMID,	"C_BAD_STREAMID" },
	{ SMMU_EVT_F_STE_FETCH,		"F_STE_FETCH" },
	{ SMMU_EVT_C_BAD_STE,		"C_BAD_STE" },
	{ SMMU_EVT_F_BAD_ATS_TREQ,	"F_BAD_ATS_TREQ" },
	{ SMMU_EVT_F_STREAM_DISABLED,	"F_STREAM_DISABLED" },
	{ SMMU_EVT_F_TRANSL_FORBIDDEN,	"F_TRANSL_FORBIDDEN" },
	{ SMMU_EVT_C_BAD_SUBSTREAMID,	"C_BAD_SUBSTREAMID" },
	{ SMMU_EVT_F_CD_FETCH,		"F_CD_FETCH" },
	{ SMMU_EVT_C_BAD_CD,		"C_BAD_CD" },
	{ SMMU_EVT_F_WALK_EABT,		"F_WALK_EABT" },
	{ SMMU_EVT_F_TRANSLATION,	"F_TRANSLATION" },
	{ SMMU_EVT_F_ADDR_SIZE,		"F_ADDR_SIZE" },
	{ SMMU_EVT_F_ACCESS,		"F_ACCESS" },
	{ SMMU_EVT_F_PERMISSION,	"F_PERMISSION" },
	{ SMMU_EVT_F_TLB_CONFLICT,	"F_TLB_CONFLICT" },
	{ SMMU_EVT_F_CFG_CONFLICT,	"F_CFG_CONFLICT" },
	{ SMMU_EVT_E_PAGE_REQUEST,	"E_PAGE_REQUEST" },
	{ SMMU_EVT_F_VMS_FETCH,		"F_VMS_FETCH" }
};

static const char *
smmu_event_name(uint8_t type)
{
	for (uint_t i = 0; i < ARRAY_SIZE(smmu_events); i++) {
		if (smmu_events[i].se_type == type)
			return (smmu_events[i].se_name);
	}

	return ("unknown");
}

static boolean_t
smmu_ratelimit(smmu_t *sc, smmu_ratelimit_t *rl, const char *what)
{
	clock_t now = ddi_get_lbolt();

	if (now - rl->srl_start >= drv_usectohz(SMMU_LOG_INTERVAL * MICROSEC)) {
		if (rl->srl_dropped != 0) {
			dev_err(sc->smmu_dip, CE_WARN, "!%" PRIu64 " %s "
			    "messages suppressed", rl->srl_dropped, what);
		}
		rl->srl_start = now;
		rl->srl_logged = 0;
		rl->srl_dropped = 0;
	}

	if (rl->srl_logged >= SMMU_LOG_BURST) {
		rl->srl_dropped++;
		return (B_FALSE);
	}

	rl->srl_logged++;
	return (B_TRUE);
}

static int
smmu_queue_alloc(smmu_t *sc, smmu_queue_t *q, uint_t log2, size_t entsize)
{
	size_t size = entsize << log2;

	q->sq_log2 = log2;
	q->sq_prod = 0;
	q->sq_cons = 0;

	return (smmu_dma_alloc(sc, size, MAX(size, 64), &q->sq_dma));
}

int
smmu_queues_alloc(smmu_t *sc)
{
	int err;

	if ((err = smmu_queue_alloc(sc, &sc->smmu_cmdq,
	    MIN(SMMU_IDR1_CMDQS(sc->smmu_idr1), SMMU_CMDQ_MAXLOG2),
	    SMMU_CMD_SIZE)) != 0) {
		return (err);
	}

	if ((err = smmu_queue_alloc(sc, &sc->smmu_evtq,
	    MIN(SMMU_IDR1_EVENTQS(sc->smmu_idr1), SMMU_EVTQ_MAXLOG2),
	    SMMU_EVT_SIZE)) != 0) {
		smmu_dma_free(&sc->smmu_cmdq.sq_dma);
		return (err);
	}

	return (0);
}

void
smmu_queues_free(smmu_t *sc)
{
	smmu_dma_free(&sc->smmu_cmdq.sq_dma);
	smmu_dma_free(&sc->smmu_evtq.sq_dma);
}

static void
smmu_cmdq_write(smmu_t *sc, uint32_t idx, uint64_t w0, uint64_t w1)
{
	smmu_queue_t *q = &sc->smmu_cmdq;
	uint64_t *cmd = (uint64_t *)(q->sq_dma.sd_va + idx * SMMU_CMD_SIZE);

	ASSERT3U(idx, <, SMMU_Q_NENT(q));
	cmd[0] = w0;
	cmd[1] = w1;
	membar_producer();
}

/*
 * The SMMU stops consuming commands when it raises CMDQ_ERR and resumes
 * when the error is acknowledged.  An illegal command is replaced with a
 * CMD_SYNC first, or the SMMU would stop at it again.
 */
static boolean_t
smmu_cmdq_error(smmu_t *sc)
{
	smmu_queue_t *q = &sc->smmu_cmdq;
	uint32_t gerrorn, cons;

	ASSERT(MUTEX_HELD(&sc->smmu_cmdq_lock));

	mutex_enter(&sc->smmu_gerr_lock);
	if (sc->smmu_wedged) {
		mutex_exit(&sc->smmu_gerr_lock);
		return (B_FALSE);
	}
	gerrorn = smmu_read32(sc, SMMU_GERRORN);
	if (((smmu_read32(sc, SMMU_GERROR) ^ gerrorn) &
	    SMMU_GERROR_CMDQ_ERR) == 0) {
		mutex_exit(&sc->smmu_gerr_lock);
		return (B_FALSE);
	}

	cons = smmu_read32(sc, SMMU_CMDQ_CONS);
	sc->smmu_cmdq_errors++;
	if (SMMU_CMDQ_CONS_ERR(cons) == SMMU_CMDQ_ERR_ILL) {
		smmu_cmdq_write(sc, SMMU_Q_IDX(q, cons),
		    SMMU_CMD_SYNC | SMMU_CMD_SYNC_0_CS_NONE, 0);
	}
	smmu_write32(sc, SMMU_GERRORN, gerrorn ^ SMMU_GERROR_CMDQ_ERR);
	mutex_exit(&sc->smmu_gerr_lock);

	dev_err(sc->smmu_dip, CE_WARN, "command queue error %u at index %u",
	    SMMU_CMDQ_CONS_ERR(cons), SMMU_Q_IDX(q, cons));
	return (B_TRUE);
}

/*
 * Wait until the SMMU has at most maxpending commands left to consume.
 */
static int
smmu_cmdq_wait(smmu_t *sc, uint32_t maxpending)
{
	smmu_queue_t *q = &sc->smmu_cmdq;
	int err = 0;

	for (uint_t us = 0; ; us += SMMU_POLL_US) {
		uint32_t pending;

		if (smmu_cmdq_error(sc))
			err = EIO;

		pending = SMMU_Q_PTR(q,
		    q->sq_prod - smmu_read32(sc, SMMU_CMDQ_CONS));
		if (pending > SMMU_Q_NENT(q))
			return (EIO);
		if (pending <= maxpending)
			return (err);
		if (us >= SMMU_TIMEOUT_US)
			return (ETIMEDOUT);

		drv_usecwait(SMMU_POLL_US);
	}
}

static int
smmu_cmdq_enqueue(smmu_t *sc, uint64_t w0, uint64_t w1)
{
	smmu_queue_t *q = &sc->smmu_cmdq;
	int err;

	if ((err = smmu_cmdq_wait(sc, SMMU_Q_NENT(q) - 1)) != 0)
		return (err);

	smmu_cmdq_write(sc, SMMU_Q_IDX(q, q->sq_prod), w0, w1);
	q->sq_prod = SMMU_Q_PTR(q, q->sq_prod + 1);
	smmu_write32(sc, SMMU_CMDQ_PROD, q->sq_prod);

	return (0);
}

/*
 * Issue one command followed by a CMD_SYNC and wait for both to complete.
 */
int
smmu_cmdq_issue(smmu_t *sc, uint64_t w0, uint64_t w1)
{
	int err;

	mutex_enter(&sc->smmu_cmdq_lock);
	if ((err = smmu_cmdq_enqueue(sc, w0, w1)) == 0 &&
	    (err = smmu_cmdq_enqueue(sc,
	    SMMU_CMD_SYNC | SMMU_CMD_SYNC_0_CS_NONE, 0)) == 0) {
		err = smmu_cmdq_wait(sc, 0);
	}
	mutex_exit(&sc->smmu_cmdq_lock);

	if (err != 0) {
		dev_err(sc->smmu_dip, CE_WARN, "command 0x%x failed: error %d",
		    (uint_t)(w0 & 0xff), err);
	}

	return (err);
}

/*
 * Word 2 is the input address of the transaction where the event has one.
 * The fetch events have the address of the failed fetch in word 3 instead
 * (IHI 0070, 7.3).
 */
static void
smmu_event_log(smmu_t *sc, const uint64_t *evt)
{
	uint8_t type = SMMU_EVT_0_TYPE(evt[0]);
	uint64_t addr = evt[2];

	sc->smmu_events++;
	if (!smmu_ratelimit(sc, &sc->smmu_evtq_rl, "event"))
		return;

	if (type == SMMU_EVT_F_STE_FETCH || type == SMMU_EVT_F_CD_FETCH ||
	    type == SMMU_EVT_F_VMS_FETCH) {
		addr = evt[3];
	}

	dev_err(sc->smmu_dip, CE_WARN, "event 0x%x (%s): stream 0x%x, "
	    "address 0x%" PRIx64 ", detail 0x%" PRIx64 " 0x%" PRIx64
	    " 0x%" PRIx64 " 0x%" PRIx64, type, smmu_event_name(type),
	    SMMU_EVT_0_SID(evt[0]), addr, evt[0], evt[1], evt[2], evt[3]);
}

static void smmu_evtq_timeout(void *);

static void
smmu_evtq_defer(smmu_t *sc)
{
	ASSERT(MUTEX_HELD(&sc->smmu_evtq_lock));

	if (sc->smmu_evtq_tid == 0)
		sc->smmu_evtq_tid = timeout(smmu_evtq_timeout, sc, 1);
}

/*
 * The event queue interrupt is raised only when the queue goes from empty
 * to not empty.  An event that arrives before CONS is written finds the
 * queue not empty and raises nothing, so PROD is read again afterwards and
 * the next pass arranged if anything is left.
 */
static void
smmu_evtq_pass(smmu_t *sc)
{
	smmu_queue_t *q = &sc->smmu_evtq;
	uint32_t prod, pending, n;

	ASSERT(MUTEX_HELD(&sc->smmu_evtq_lock));

	if (sc->smmu_wedged)
		return;

	prod = smmu_read32(sc, SMMU_EVENTQ_PROD);
	membar_consumer();
	pending = MIN(SMMU_Q_PTR(q, prod - q->sq_cons), SMMU_Q_NENT(q));

	/*
	 * After EVENTQ_ABT_ERR the SMMU may have advanced PROD past records
	 * that it failed to write, so once the global error handler has
	 * flagged one, everything up to PROD is dropped unread.
	 */
	n = MIN(pending, SMMU_EVTQ_BUDGET);
	for (uint32_t i = 0; i < n && sc->smmu_evtq_abt == 0; i++) {
		uint64_t evt[SMMU_EVT_WORDS];

		bcopy(q->sq_dma.sd_va +
		    SMMU_Q_IDX(q, q->sq_cons) * SMMU_EVT_SIZE, evt,
		    sizeof (evt));
		q->sq_cons = SMMU_Q_PTR(q, q->sq_cons + 1);
		smmu_event_log(sc, evt);
	}
	membar_consumer();

	if (atomic_swap_uint(&sc->smmu_evtq_abt, 0) != 0) {
		sc->smmu_evtq_discards += SMMU_Q_PTR(q, prod - q->sq_cons);
		q->sq_cons = SMMU_Q_PTR(q, prod);
	}

	if ((prod ^ sc->smmu_evtq_ovack) & SMMU_Q_OVFLG) {
		sc->smmu_evtq_ovack ^= SMMU_Q_OVFLG;
		sc->smmu_evtq_overflows++;
	}

	smmu_write32(sc, SMMU_EVENTQ_CONS, q->sq_cons | sc->smmu_evtq_ovack);
	sc->smmu_evtq_last = ddi_get_lbolt();

	prod = smmu_read32(sc, SMMU_EVENTQ_PROD);
	if (SMMU_Q_PTR(q, prod - q->sq_cons) != 0)
		smmu_evtq_defer(sc);
}

static void
smmu_evtq_timeout(void *arg)
{
	smmu_t *sc = arg;

	mutex_enter(&sc->smmu_evtq_lock);
	sc->smmu_evtq_tid = 0;
	smmu_evtq_pass(sc);
	mutex_exit(&sc->smmu_evtq_lock);
}

/*
 * A stream that faults continuously raises this interrupt each time the
 * queue is emptied.  Only one pass is made per clock tick; an interrupt
 * that arrives sooner leaves the queue alone, which also holds off further
 * interrupts, and the timeout makes the next pass.
 */
uint_t
smmu_evtq_intr(caddr_t arg1, caddr_t arg2 __unused)
{
	smmu_t *sc = (smmu_t *)arg1;

	mutex_enter(&sc->smmu_evtq_lock);
	if (sc->smmu_evtq_last == ddi_get_lbolt())
		smmu_evtq_defer(sc);
	else
		smmu_evtq_pass(sc);
	mutex_exit(&sc->smmu_evtq_lock);

	return (DDI_INTR_CLAIMED);
}

/*
 * Acknowledge every active global error except CMDQ_ERR, which belongs to
 * the thread that is issuing commands.
 */
static uint32_t
smmu_gerr_ack(smmu_t *sc)
{
	uint32_t gerrorn, active;

	ASSERT(MUTEX_HELD(&sc->smmu_gerr_lock));

	if (sc->smmu_wedged)
		return (0);

	gerrorn = smmu_read32(sc, SMMU_GERRORN);
	active = (smmu_read32(sc, SMMU_GERROR) ^ gerrorn) & SMMU_GERROR_ALL;
	if ((active & ~SMMU_GERROR_CMDQ_ERR) != 0) {
		smmu_write32(sc, SMMU_GERRORN,
		    gerrorn ^ (active & ~SMMU_GERROR_CMDQ_ERR));
	}

	return (active);
}

uint32_t
smmu_gerr_clear(smmu_t *sc)
{
	uint32_t active;

	mutex_enter(&sc->smmu_gerr_lock);
	active = smmu_gerr_ack(sc);
	mutex_exit(&sc->smmu_gerr_lock);

	return (active);
}

void
smmu_set_failed(smmu_t *sc)
{
	mutex_enter(&sc->smmu_gerr_lock);
	sc->smmu_failed = B_TRUE;
	mutex_exit(&sc->smmu_gerr_lock);
}

boolean_t
smmu_has_failed(smmu_t *sc)
{
	boolean_t failed;

	mutex_enter(&sc->smmu_gerr_lock);
	failed = sc->smmu_failed;
	mutex_exit(&sc->smmu_gerr_lock);

	return (failed);
}

uint_t
smmu_gerr_intr(caddr_t arg1, caddr_t arg2 __unused)
{
	smmu_t *sc = (smmu_t *)arg1;
	uint32_t active;

	mutex_enter(&sc->smmu_gerr_lock);
	active = smmu_gerr_ack(sc);
	if (active != 0) {
		sc->smmu_gerrors++;
		if (active & SMMU_GERROR_SFM_ERR)
			sc->smmu_failed = B_TRUE;
		if (active & SMMU_GERROR_EVENTQ_ABT_ERR)
			atomic_swap_uint(&sc->smmu_evtq_abt, 1);
		if (smmu_ratelimit(sc, &sc->smmu_gerr_rl, "global error")) {
			dev_err(sc->smmu_dip, CE_WARN, "global error 0x%x%s",
			    active, (active & SMMU_GERROR_SFM_ERR) ?
			    ": service failure mode" : "");
		}
	}
	mutex_exit(&sc->smmu_gerr_lock);

	return (DDI_INTR_CLAIMED);
}
