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
 * SMMUv3 takeover from the firmware, rollback and shutdown.
 */

#include <sys/types.h>
#include <sys/cmn_err.h>
#include <sys/ddi.h>
#include <sys/promif.h>
#include <sys/smmu_impl.h>
#include <sys/sunddi.h>
#include <sys/sysmacros.h>
#include <sys/systm.h>

static void
smmu_wedge(smmu_t *sc)
{
	mutex_enter(&sc->smmu_gerr_lock);
	mutex_enter(&sc->smmu_evtq_lock);
	sc->smmu_wedged = B_TRUE;
	mutex_exit(&sc->smmu_evtq_lock);
	mutex_exit(&sc->smmu_gerr_lock);
}

/*
 * Updating a field of CR0 or IRQ_CTRL while an earlier update is pending
 * is unpredictable (IHI 0070, 6.3.9), so after a missing acknowledgement
 * nothing more is written.  smmu_wedged is set with both interrupt locks
 * held so that no handler writes a register after it.
 */
static int
smmu_write32_ack(smmu_t *sc, uint32_t off, uint32_t ackoff, uint32_t val)
{
	int err;

	if (sc->smmu_wedged)
		return (EIO);

	smmu_write32(sc, off, val);
	if ((err = smmu_wait32(sc, ackoff, UINT32_MAX, val)) != 0)
		smmu_wedge(sc);

	return (err);
}

static int
smmu_cr0_write(smmu_t *sc, uint32_t cr0)
{
	int err;

	if ((err = smmu_write32_ack(sc, SMMU_CR0, SMMU_CR0ACK, cr0)) == 0)
		sc->smmu_cr0 = cr0;

	return (err);
}

static int
smmu_gbpa_update(smmu_t *sc, uint32_t gbpa)
{
	int err;

	if ((err = smmu_wait32(sc, SMMU_GBPA, SMMU_GBPA_UPDATE, 0)) != 0)
		return (err);

	smmu_write32(sc, SMMU_GBPA, gbpa | SMMU_GBPA_UPDATE);
	return (smmu_wait32(sc, SMMU_GBPA, SMMU_GBPA_UPDATE, 0));
}

static boolean_t
smmu_supported(smmu_t *sc)
{
	const char *why = NULL;
	uint32_t cr0 = smmu_read32(sc, SMMU_CR0);

	if (cr0 != smmu_read32(sc, SMMU_CR0ACK) ||
	    smmu_read32(sc, SMMU_IRQ_CTRL) !=
	    smmu_read32(sc, SMMU_IRQ_CTRLACK) ||
	    (smmu_read32(sc, SMMU_GBPA) & SMMU_GBPA_UPDATE)) {
		why = "a register update is pending";
	} else if (!(sc->smmu_flags & SMMU_F_COHERENT)) {
		why = "it is not cache coherent";
	} else if (sc->smmu_idr1 & (SMMU_IDR1_TABLES_PRESET |
	    SMMU_IDR1_QUEUES_PRESET | SMMU_IDR1_REL)) {
		why = "its tables or queues are preset";
	} else if (!sc->smmu_iort->aiu_wired) {
		why = "it has no wired event and global error interrupts";
	}

	if (why != NULL) {
		dev_err(sc->smmu_dip, CE_WARN, "not enabling the SMMU: %s",
		    why);
		return (B_FALSE);
	}

	return (B_TRUE);
}

/*
 * Clear SMMUEN, then the queue enables, then ATSCHK.
 */
static int
smmu_cr0_down(smmu_t *sc)
{
	int err;

	if ((err = smmu_cr0_write(sc,
	    sc->smmu_cr0 & ~SMMU_CR0_SMMUEN)) != 0 ||
	    (err = smmu_cr0_write(sc, sc->smmu_cr0 & SMMU_CR0_ATSCHK)) != 0) {
		return (err);
	}

	return (smmu_cr0_write(sc, 0));
}

static int
smmu_intr_alloc(smmu_t *sc)
{
	uint_t pri[SMMU_NINTR];
	int n, actual = 0;

	if (ddi_intr_get_nintrs(sc->smmu_dip, DDI_INTR_TYPE_FIXED, &n) !=
	    DDI_SUCCESS || n != SMMU_NINTR) {
		return (ENXIO);
	}

	if (ddi_intr_alloc(sc->smmu_dip, sc->smmu_intr, DDI_INTR_TYPE_FIXED,
	    0, SMMU_NINTR, &actual, DDI_INTR_ALLOC_STRICT) != DDI_SUCCESS) {
		return (ENXIO);
	}

	for (int i = 0; i < SMMU_NINTR; i++) {
		if (ddi_intr_get_pri(sc->smmu_intr[i], &pri[i]) !=
		    DDI_SUCCESS || pri[i] >= ddi_intr_get_hilevel_pri()) {
			for (i = 0; i < SMMU_NINTR; i++)
				(void) ddi_intr_free(sc->smmu_intr[i]);
			return (ENXIO);
		}
	}

	mutex_init(&sc->smmu_evtq_lock, NULL, MUTEX_DRIVER,
	    DDI_INTR_PRI(pri[SMMU_INTR_EVTQ]));
	mutex_init(&sc->smmu_gerr_lock, NULL, MUTEX_DRIVER,
	    DDI_INTR_PRI(pri[SMMU_INTR_GERR]));
	sc->smmu_flags |= SMMU_F_INTR_ALLOC;

	return (0);
}

static void
smmu_intr_remove(smmu_t *sc)
{
	timeout_id_t tid;

	while (sc->smmu_nintr_added > 0) {
		uint_t i = --sc->smmu_nintr_added;

		(void) ddi_intr_disable(sc->smmu_intr[i]);
		(void) ddi_intr_remove_handler(sc->smmu_intr[i]);
	}

	for (;;) {
		mutex_enter(&sc->smmu_evtq_lock);
		tid = sc->smmu_evtq_tid;
		sc->smmu_evtq_tid = 0;
		mutex_exit(&sc->smmu_evtq_lock);
		if (tid == 0)
			break;
		(void) untimeout(tid);
	}
}

static void
smmu_intr_free(smmu_t *sc)
{
	if (!(sc->smmu_flags & SMMU_F_INTR_ALLOC))
		return;

	for (int i = 0; i < SMMU_NINTR; i++)
		(void) ddi_intr_free(sc->smmu_intr[i]);
	mutex_destroy(&sc->smmu_evtq_lock);
	mutex_destroy(&sc->smmu_gerr_lock);
	sc->smmu_flags &= ~SMMU_F_INTR_ALLOC;
}

static int
smmu_intr_add(smmu_t *sc)
{
	static ddi_intr_handler_t * const handlers[SMMU_NINTR] = {
		[SMMU_INTR_EVTQ] = smmu_evtq_intr,
		[SMMU_INTR_GERR] = smmu_gerr_intr
	};

	for (uint_t i = 0; i < SMMU_NINTR; i++) {
		if (ddi_intr_add_handler(sc->smmu_intr[i], handlers[i],
		    (caddr_t)sc, NULL) != DDI_SUCCESS) {
			return (ENXIO);
		}
		if (ddi_intr_enable(sc->smmu_intr[i]) != DDI_SUCCESS) {
			(void) ddi_intr_remove_handler(sc->smmu_intr[i]);
			return (ENXIO);
		}
		sc->smmu_nintr_added = i + 1;
	}

	return (0);
}

/*
 * Take the SMMU from the firmware.  CR0 enables are set one at a time and
 * each is acknowledged before the next (IHI 0070, 6.3.9).  ATSCHK is set
 * first and cleared last so that it never changes while SMMUEN is set.
 */
static int
smmu_hw_enable(smmu_t *sc)
{
	uint32_t cr0 = 0;
	uint32_t cr2 = SMMU_CR2_RECINVSID;
	int err;

	if (sc->smmu_cr0 & SMMU_CR0_SMMUEN) {
		dev_err(sc->smmu_dip, CE_WARN, "the SMMU was handed over "
		    "enabled; its streams abort during the takeover");
		if ((err = smmu_gbpa_update(sc,
		    sc->smmu_fw_gbpa | SMMU_GBPA_ABORT)) != 0) {
			smmu_wedge(sc);
			return (err);
		}
	}

	if ((err = smmu_write32_ack(sc, SMMU_IRQ_CTRL, SMMU_IRQ_CTRLACK,
	    0)) != 0 || (err = smmu_cr0_down(sc)) != 0) {
		return (err);
	}

	if (sc->smmu_idr0 & SMMU_IDR0_ATS) {
		cr0 |= SMMU_CR0_ATSCHK;
		if ((err = smmu_cr0_write(sc, cr0)) != 0)
			return (err);
	}

	if (sc->smmu_idr0 & SMMU_IDR0_BTM)
		cr2 |= SMMU_CR2_PTM;

	smmu_write32(sc, SMMU_CR1,
	    SMMU_CR1_TABLE_SH_IS | SMMU_CR1_TABLE_OC_WB | SMMU_CR1_TABLE_IC_WB |
	    SMMU_CR1_QUEUE_SH_IS | SMMU_CR1_QUEUE_OC_WB | SMMU_CR1_QUEUE_IC_WB);
	smmu_write32(sc, SMMU_CR2, cr2);

	smmu_write64(sc, SMMU_STRTAB_BASE, SMMU_STRTAB_BASE_RA |
	    (sc->smmu_strtab.sd_pa & SMMU_STRTAB_BASE_ADDR));
	if (sc->smmu_flags & SMMU_F_STRTAB_2LVL) {
		smmu_write32(sc, SMMU_STRTAB_BASE_CFG,
		    SMMU_STRTAB_BASE_CFG_FMT_2LVL |
		    SMMU_STRTAB_BASE_CFG_SPLIT(SMMU_STRTAB_SPLIT) |
		    SMMU_STRTAB_BASE_CFG_LOG2SIZE(sc->smmu_strtab_log2));
	} else {
		smmu_write32(sc, SMMU_STRTAB_BASE_CFG,
		    SMMU_STRTAB_BASE_CFG_FMT_LINEAR |
		    SMMU_STRTAB_BASE_CFG_LOG2SIZE(sc->smmu_strtab_log2));
	}

	smmu_write64(sc, SMMU_CMDQ_BASE, SMMU_Q_BASE_RWA |
	    (sc->smmu_cmdq.sq_dma.sd_pa & SMMU_Q_BASE_ADDR) |
	    SMMU_Q_BASE_LOG2SIZE(sc->smmu_cmdq.sq_log2));
	smmu_write32(sc, SMMU_CMDQ_PROD, 0);
	smmu_write32(sc, SMMU_CMDQ_CONS, 0);

	cr0 |= SMMU_CR0_CMDQEN;
	if ((err = smmu_cr0_write(sc, cr0)) != 0)
		return (err);

	if (smmu_gerr_clear(sc) & SMMU_GERROR_SFM_ERR)
		return (EIO);

	if ((err = smmu_cmdq_issue(sc, SMMU_CMD_CFGI_STE_RANGE,
	    SMMU_CMD_CFGI_1_RANGE_ALL)) != 0) {
		return (err);
	}
	if ((sc->smmu_idr0 & SMMU_IDR0_HYP) &&
	    (err = smmu_cmdq_issue(sc, SMMU_CMD_TLBI_EL2_ALL, 0)) != 0) {
		return (err);
	}
	if ((err = smmu_cmdq_issue(sc, SMMU_CMD_TLBI_NSNH_ALL, 0)) != 0)
		return (err);

	smmu_write64(sc, SMMU_EVENTQ_BASE, SMMU_Q_BASE_RWA |
	    (sc->smmu_evtq.sq_dma.sd_pa & SMMU_Q_BASE_ADDR) |
	    SMMU_Q_BASE_LOG2SIZE(sc->smmu_evtq.sq_log2));
	smmu_write32(sc, SMMU_EVENTQ_PROD, 0);
	smmu_write32(sc, SMMU_EVENTQ_CONS, 0);

	cr0 |= SMMU_CR0_EVENTQEN;
	if ((err = smmu_cr0_write(sc, cr0)) != 0)
		return (err);

	if (sc->smmu_idr0 & SMMU_IDR0_MSI) {
		smmu_write64(sc, SMMU_GERROR_IRQ_CFG0, 0);
		smmu_write64(sc, SMMU_EVENTQ_IRQ_CFG0, 0);
	}

	if ((err = smmu_intr_add(sc)) != 0 ||
	    (err = smmu_write32_ack(sc, SMMU_IRQ_CTRL, SMMU_IRQ_CTRLACK,
	    SMMU_IRQ_CTRL_EVENTQ_IRQEN | SMMU_IRQ_CTRL_GERROR_IRQEN)) != 0) {
		return (err);
	}

	return (smmu_cr0_write(sc, cr0 | SMMU_CR0_SMMUEN));
}

/*
 * Undo a failed smmu_hw_enable().  Returns B_FALSE if the SMMU did not
 * acknowledge, in which case it may still be using its tables and queues.
 */
static boolean_t
smmu_hw_disable(smmu_t *sc)
{
	(void) smmu_write32_ack(sc, SMMU_IRQ_CTRL, SMMU_IRQ_CTRLACK, 0);
	(void) smmu_cr0_down(sc);

	return (!sc->smmu_wedged);
}

int
smmu_bringup(smmu_t *sc)
{
	int err;

	if (!smmu_supported(sc))
		return (ENOTSUP);

	if ((err = smmu_intr_alloc(sc)) != 0) {
		dev_err(sc->smmu_dip, CE_WARN, "failed to allocate "
		    "interrupts");
		return (err);
	}

	if ((err = smmu_strtab_alloc(sc)) != 0)
		goto fail_intr;

	if ((err = smmu_queues_alloc(sc)) != 0)
		goto fail_strtab;

	sc->smmu_cr0 = smmu_read32(sc, SMMU_CR0);
	if ((err = smmu_hw_enable(sc)) != 0) {
		if (!smmu_hw_disable(sc)) {
			dev_err(sc->smmu_dip, CE_WARN, "failed to enable the "
			    "SMMU: error %d; it does not respond and its "
			    "state is unknown", err);
			smmu_intr_remove(sc);
			return (err);
		}
		dev_err(sc->smmu_dip, CE_WARN, "failed to enable the SMMU: "
		    "error %d; leaving it disabled", err);
		smmu_intr_remove(sc);
		goto fail_queues;
	}

	sc->smmu_flags |= SMMU_F_ENABLED;

	if (smmu_gbpa_update(sc, sc->smmu_fw_gbpa | SMMU_GBPA_ABORT) != 0)
		dev_err(sc->smmu_dip, CE_WARN, "failed to set GBPA to abort");

	/* Edges raised before the handlers were added are not replayed. */
	(void) smmu_gerr_intr((caddr_t)sc, NULL);
	(void) smmu_evtq_intr((caddr_t)sc, NULL);

	if (smmu_has_failed(sc)) {
		dev_err(sc->smmu_dip, CE_WARN, "enabled, but the SMMU reports "
		    "service failure mode");
		return (EIO);
	}

	dev_err(sc->smmu_dip, CE_CONT, "?enabled: %s stream table of %u "
	    "StreamID bits, %" PRIu64 " streams bypass with attributes "
	    "0x%" PRIx64 ", all others abort\n",
	    (sc->smmu_flags & SMMU_F_STRTAB_2LVL) ? "two-level" : "linear",
	    sc->smmu_strtab_log2, sc->smmu_nbypass, sc->smmu_ste1 >> 32);

	return (0);

fail_queues:
	smmu_queues_free(sc);
fail_strtab:
	smmu_strtab_free(sc);
fail_intr:
	smmu_intr_free(sc);
	return (err);
}

/*
 * Disable an SMMU that this driver enabled, leaving GBPA at abort.  This
 * runs with the system shutting down and other CPUs still running, so it
 * takes no locks, and it stops at the first register update that is not
 * acknowledged.  SMMUEN is not cleared unless GBPA is known to be at abort.
 */
int
smmu_quiesce(smmu_t *sc)
{
	int inst = ddi_get_instance(sc->smmu_dip);
	const char *reg = "GBPA";
	uint32_t cr0;

	if (panicstr != NULL || !(sc->smmu_flags & SMMU_F_ENABLED) ||
	    sc->smmu_wedged || sc->smmu_reset_done) {
		return (DDI_SUCCESS);
	}

	/* ATS is turned off while the SMMU can still reach the devices. */
	if (!sc->smmu_quiesced)
		smmu_dev_ats_off(sc);
	sc->smmu_quiesced = B_TRUE;

	if (!(smmu_read32(sc, SMMU_GBPA) & SMMU_GBPA_ABORT) &&
	    smmu_gbpa_update(sc, sc->smmu_fw_gbpa | SMMU_GBPA_ABORT) != 0) {
		goto fail;
	}

	reg = "IRQ_CTRL";
	smmu_write32(sc, SMMU_IRQ_CTRL, 0);
	if (smmu_wait32(sc, SMMU_IRQ_CTRLACK, UINT32_MAX, 0) != 0)
		goto fail;

	reg = "CR0";
	cr0 = smmu_read32(sc, SMMU_CR0) & ~SMMU_CR0_SMMUEN;
	smmu_write32(sc, SMMU_CR0, cr0);
	if (smmu_wait32(sc, SMMU_CR0ACK, UINT32_MAX, cr0) != 0)
		goto fail;

	cr0 &= SMMU_CR0_ATSCHK;
	smmu_write32(sc, SMMU_CR0, cr0);
	if (smmu_wait32(sc, SMMU_CR0ACK, UINT32_MAX, cr0) != 0)
		goto fail;

	smmu_write32(sc, SMMU_CR0, 0);
	if (smmu_wait32(sc, SMMU_CR0ACK, UINT32_MAX, 0) != 0)
		goto fail;

	sc->smmu_reset_done = B_TRUE;
	prom_printf("smmu%d: disabled for reset, GBPA at abort\n", inst);
	return (DDI_SUCCESS);

fail:
	prom_printf("smmu%d: %s update not acknowledged at reset "
	    "(CR0 0x%x CR0ACK 0x%x GBPA 0x%x)\n", inst, reg,
	    smmu_read32(sc, SMMU_CR0), smmu_read32(sc, SMMU_CR0ACK),
	    smmu_read32(sc, SMMU_GBPA));
	return (DDI_FAILURE);
}
