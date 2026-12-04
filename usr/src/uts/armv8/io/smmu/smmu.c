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
 * Arm System Memory Management Unit version 3 (IHI 0070).
 *
 * One instance attaches to each SMMUv3 node of the ACPI IORT.  The driver
 * does not translate yet.  When enabled, it takes the SMMU over from the
 * firmware with a stream table in which every StreamID that the IORT routes
 * to the SMMU (PCI requester IDs, named components and reserved memory
 * range nodes) bypasses translation and every other StreamID is invalid.
 *
 * Tunables
 *
 * smmu_enable (default 0).  When 0 the driver reads the ID registers and
 * changes nothing in the SMMU.  Set it with "set smmu:smmu_enable = 1" in
 * /etc/system, or with a smmu_enable boot property ("set smmu_enable=1" at
 * the loader prompt or in loader.conf).  The boot property wins, so
 * smmu_enable=0 from the loader overrides /etc/system.
 *
 * smmu_enable_only (boot property, default absent).  A comma separated
 * list of register base addresses in hexadecimal, for example
 * "set smmu_enable_only=0x13000000".  When present, smmu_enable applies
 * only to the instances listed.  A list that is not exactly of that form
 * selects no instance.
 *
 * Policy
 *
 * - A transaction from a stream without a valid stream table entry is
 *   terminated with an abort and reported as C_BAD_STE or C_BAD_STREAMID.
 *   Devices that the firmware left doing DMA and that the IORT does not
 *   describe stop working when the SMMU is enabled.
 * - SMMU_GBPA, which governs all streams while SMMUEN is clear, is left as
 *   the firmware set it until SMMUEN is set, so that devices already in use
 *   keep working during the takeover.  It is then set to abort, which has
 *   no effect while SMMUEN stays set.
 * - An SMMU that is handed over with SMMUEN set is taken over as well.
 *   GBPA is set to abort first, so every stream aborts from the moment
 *   SMMUEN is cleared until it is set again with the new stream table.
 * - An SMMU with a CR0, IRQ_CTRL or GBPA update still pending is left
 *   alone.
 * - Bypass entries carry the attribute overrides of the firmware's GBPA
 *   (MemAttr, MTCFG, ALLOCCFG, SHCFG, PRIVCFG, INSTCFG) where IDR1 says the
 *   SMMU implements them, so a stream is treated after the takeover as it
 *   was before.
 * - If the takeover fails and the SMMU acknowledges being disabled again,
 *   it is left disabled with GBPA unchanged: the state smmu_enable=0 would
 *   have left.  If it was handed over enabled its old configuration is
 *   gone, and GBPA stays at abort.  If a CR0 or IRQ_CTRL update is never
 *   acknowledged the state of the SMMU is unknown: it is not written to
 *   again, and the tables and queues it may still be using are not freed.
 * - After a command fails or the SMMU reports service failure mode, what
 *   the SMMU enforces is unknown and the stream interfaces return EIO.
 * - ATS translation requests are refused (STE.EATS is 0) and, where ATS is
 *   implemented, CR0.ATSCHK makes the SMMU check transactions that claim to
 *   be translated already.
 * - An SMMU that is not cache coherent, has preset tables or queues, or
 *   lacks wired event and global error interrupts is not enabled.  The
 *   COHACC flag of the IORT decides coherency, not IDR0.
 * - The stream table covers only the StreamID bits that the IORT uses: a
 *   two-level table with an 8 bit split when that is more than 8 bits and
 *   the SMMU has two-level tables, a linear table otherwise.
 * - An enabled SMMU is never detached.  On an orderly reboot, halt or
 *   power off (a CB_CL_MDBOOT callback, which mdboot() runs before it
 *   resets the system; devo_quiesce does the same) it is disabled and GBPA
 *   is put back to the value the firmware handed over, because the firmware
 *   that runs next expects its devices to work as it left them.  On the
 *   Spark that value is bypass, so from then until the reset every device
 *   has the access it had before the driver attached.  Nothing is done in
 *   the panic path: the SMMU stays enabled.
 *
 * Locking
 *
 * smmu_strtab_lock protects stream table entries.  smmu_cmdq_lock protects
 * the command queue and is held until the commands have completed.
 * smmu_gerr_lock serialises writes to GERRORN.  The order is
 * smmu_strtab_lock, smmu_cmdq_lock, smmu_gerr_lock.  smmu_evtq_lock protects
 * the event queue; it is taken after smmu_gerr_lock where smmu_wedged is
 * set and is otherwise not held with any other lock.  smmu_list_lock
 * protects the list of instances and is not held with any other lock.
 * Both interrupt handlers take one lock and do a bounded amount of work.
 */

#include <sys/types.h>
#include <sys/callb.h>
#include <sys/cmn_err.h>
#include <sys/conf.h>
#include <sys/ddi.h>
#include <sys/kmem.h>
#include <sys/list.h>
#include <sys/modctl.h>
#include <sys/pci.h>
#include <sys/smmu_impl.h>
#include <sys/sunddi.h>
#include <sys/sysmacros.h>
#include <sys/systm.h>

int smmu_enable = 0;

static kmutex_t smmu_list_lock;
static list_t smmu_list;

static const uint8_t smmu_oas_bits[] = { 32, 36, 40, 42, 44, 48, 52 };

uint32_t
smmu_read32(smmu_t *sc, uint32_t off)
{
	return (ddi_get32(sc->smmu_regh, (uint32_t *)(sc->smmu_regs + off)));
}

void
smmu_write32(smmu_t *sc, uint32_t off, uint32_t val)
{
	ddi_put32(sc->smmu_regh, (uint32_t *)(sc->smmu_regs + off), val);
}

void
smmu_write64(smmu_t *sc, uint32_t off, uint64_t val)
{
	ddi_put64(sc->smmu_regh, (uint64_t *)(sc->smmu_regs + off), val);
}

static int
smmu_wait32(smmu_t *sc, uint32_t off, uint32_t mask, uint32_t val)
{
	for (uint_t us = 0; ; us += SMMU_POLL_US) {
		if ((smmu_read32(sc, off) & mask) == val)
			return (0);
		if (us >= SMMU_TIMEOUT_US)
			return (ETIMEDOUT);
		drv_usecwait(SMMU_POLL_US);
	}
}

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

int
smmu_dma_alloc(smmu_t *sc, size_t size, size_t align, smmu_dma_t *dma)
{
	ddi_dma_attr_t dma_attr = {
		.dma_attr_version = DMA_ATTR_V0,
		.dma_attr_addr_lo = 0,
		.dma_attr_addr_hi = (1ULL << sc->smmu_oas) - 1,
		.dma_attr_count_max = UINT64_MAX,
		.dma_attr_align = align,
		.dma_attr_burstsizes = 0,
		.dma_attr_minxfer = 1,
		.dma_attr_maxxfer = UINT64_MAX,
		.dma_attr_seg = UINT64_MAX,
		.dma_attr_sgllen = 1,
		.dma_attr_granular = 1,
		.dma_attr_flags = 0
	};
	ddi_device_acc_attr_t acc_attr = {
		.devacc_attr_version = DDI_DEVICE_ATTR_V0,
		.devacc_attr_endian_flags = DDI_NEVERSWAP_ACC,
		.devacc_attr_dataorder = DDI_STRICTORDER_ACC
	};
	ddi_dma_cookie_t cookie;
	size_t real_size;
	uint_t ncookies;

	bzero(dma, sizeof (*dma));

	if (ddi_dma_alloc_handle(sc->smmu_dip, &dma_attr, DDI_DMA_SLEEP, NULL,
	    &dma->sd_dmah) != DDI_SUCCESS) {
		goto fail;
	}

	if (ddi_dma_mem_alloc(dma->sd_dmah, size, &acc_attr,
	    DDI_DMA_CONSISTENT, DDI_DMA_SLEEP, NULL, &dma->sd_va, &real_size,
	    &dma->sd_acch) != DDI_SUCCESS) {
		goto fail_handle;
	}

	bzero(dma->sd_va, real_size);

	if (ddi_dma_addr_bind_handle(dma->sd_dmah, NULL, dma->sd_va,
	    real_size, DDI_DMA_RDWR | DDI_DMA_CONSISTENT, DDI_DMA_SLEEP, NULL,
	    &cookie, &ncookies) != DDI_DMA_MAPPED) {
		goto fail_mem;
	}

	if (ncookies != 1 || cookie.dmac_size < size ||
	    (cookie.dmac_laddress & (align - 1)) != 0) {
		(void) ddi_dma_unbind_handle(dma->sd_dmah);
		goto fail_mem;
	}

	dma->sd_pa = cookie.dmac_laddress;
	return (0);

fail_mem:
	ddi_dma_mem_free(&dma->sd_acch);
fail_handle:
	ddi_dma_free_handle(&dma->sd_dmah);
fail:
	bzero(dma, sizeof (*dma));
	dev_err(sc->smmu_dip, CE_WARN, "failed to allocate %lu bytes of DMA "
	    "memory", (ulong_t)size);
	return (ENOMEM);
}

void
smmu_dma_free(smmu_dma_t *dma)
{
	if (dma->sd_dmah == NULL)
		return;

	(void) ddi_dma_unbind_handle(dma->sd_dmah);
	ddi_dma_mem_free(&dma->sd_acch);
	ddi_dma_free_handle(&dma->sd_dmah);
	bzero(dma, sizeof (*dma));
}

/*
 * Whether base is in a list of the form "0x13000000,0x13800000".  Sets
 * *validp to B_FALSE if any part of the list is not of that form.
 */
static boolean_t
smmu_base_listed(const char *list, uint64_t base, boolean_t *validp)
{
	boolean_t found = B_FALSE;
	const char *p = list;

	*validp = B_FALSE;

	for (;;) {
		uint64_t val = 0;
		uint_t ndigits = 0;

		if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
			p += 2;

		for (; ; p++, ndigits++) {
			uint_t digit;

			if (*p >= '0' && *p <= '9')
				digit = *p - '0';
			else if (*p >= 'a' && *p <= 'f')
				digit = *p - 'a' + 10;
			else if (*p >= 'A' && *p <= 'F')
				digit = *p - 'A' + 10;
			else
				break;

			if (ndigits >= 16)
				return (B_FALSE);
			val = (val << 4) | digit;
		}

		if (ndigits == 0)
			return (B_FALSE);
		if (val == base)
			found = B_TRUE;
		if (*p == '\0')
			break;
		if (*p != ',')
			return (B_FALSE);
		p++;
	}

	*validp = B_TRUE;
	return (found);
}

static boolean_t
smmu_enable_wanted(smmu_t *sc)
{
	dev_info_t *root = ddi_root_node();
	boolean_t want = (smmu_enable != 0);
	boolean_t valid;
	char *val;

	if (ddi_prop_lookup_string(DDI_DEV_T_ANY, root, DDI_PROP_DONTPASS,
	    "smmu_enable", &val) == DDI_PROP_SUCCESS) {
		want = (strcmp(val, "1") == 0 || strcmp(val, "true") == 0);
		ddi_prop_free(val);
	}

	if (!want || !ddi_prop_exists(DDI_DEV_T_ANY, root, DDI_PROP_DONTPASS,
	    "smmu_enable_only")) {
		return (want);
	}

	if (ddi_prop_lookup_string(DDI_DEV_T_ANY, root, DDI_PROP_DONTPASS,
	    "smmu_enable_only", &val) != DDI_PROP_SUCCESS) {
		dev_err(sc->smmu_dip, CE_WARN, "smmu_enable_only is not a "
		    "string; selecting no SMMU");
		return (B_FALSE);
	}

	want = smmu_base_listed(val, sc->smmu_iort->aiu_base, &valid);
	ddi_prop_free(val);
	if (!valid) {
		dev_err(sc->smmu_dip, CE_WARN, "smmu_enable_only is not a "
		    "list of base addresses; selecting no SMMU");
		return (B_FALSE);
	}

	return (want);
}

static void
smmu_identify(smmu_t *sc)
{
	uint32_t aidr = smmu_read32(sc, SMMU_AIDR);
	uint32_t idr0, idr1, idr5;
	uint_t oas;

	idr0 = sc->smmu_idr0 = smmu_read32(sc, SMMU_IDR0);
	idr1 = sc->smmu_idr1 = smmu_read32(sc, SMMU_IDR1);
	sc->smmu_idr3 = smmu_read32(sc, SMMU_IDR3);
	idr5 = sc->smmu_idr5 = smmu_read32(sc, SMMU_IDR5);
	sc->smmu_fw_cr0 = smmu_read32(sc, SMMU_CR0);
	sc->smmu_fw_gbpa = smmu_read32(sc, SMMU_GBPA) & ~SMMU_GBPA_UPDATE;

	sc->smmu_sid_bits = MIN(SMMU_IDR1_SIDSIZE(idr1), 32);
	oas = SMMU_IDR5_OAS(idr5);
	sc->smmu_oas = (oas < ARRAY_SIZE(smmu_oas_bits)) ?
	    smmu_oas_bits[oas] : 48;

	if (sc->smmu_iort->aiu_cohacc)
		sc->smmu_flags |= SMMU_F_COHERENT;

	if (idr1 & SMMU_IDR1_ATTR_TYPES_OVR) {
		uint32_t gbpa = sc->smmu_fw_gbpa;

		sc->smmu_ste1 |= SMMU_STE1_ALLOCCFG(SMMU_GBPA_ALLOCCFG(gbpa)) |
		    SMMU_STE1_SHCFG(SMMU_GBPA_SHCFG(gbpa));
		/* STE.MemAttr must be zero unless MTCFG is set. */
		if (SMMU_GBPA_MTCFG(gbpa) != 0) {
			sc->smmu_ste1 |= SMMU_STE1_MTCFG(1) |
			    SMMU_STE1_MEMATTR(SMMU_GBPA_MEMATTR(gbpa));
		}
	}
	if (idr1 & SMMU_IDR1_ATTR_PERMS_OVR) {
		uint32_t gbpa = sc->smmu_fw_gbpa;

		sc->smmu_ste1 |= SMMU_STE1_PRIVCFG(SMMU_GBPA_PRIVCFG(gbpa)) |
		    SMMU_STE1_INSTCFG(SMMU_GBPA_INSTCFG(gbpa));
	}

	dev_err(sc->smmu_dip, CE_CONT, "?SMMUv%u.%u at 0x%" PRIx64
	    ": IDR0 0x%08x IDR1 0x%08x IDR3 0x%08x IDR5 0x%08x\n",
	    3 + SMMU_AIDR_MAJOR(aidr), SMMU_AIDR_MINOR(aidr),
	    sc->smmu_iort->aiu_base, idr0, idr1, sc->smmu_idr3, idr5);
	dev_err(sc->smmu_dip, CE_CONT, "?%u StreamID bits, %u SubstreamID "
	    "bits, %u bit output addresses, %s stream table, command queue "
	    "2^%u, event queue 2^%u\n", sc->smmu_sid_bits,
	    SMMU_IDR1_SSIDSIZE(idr1), sc->smmu_oas,
	    SMMU_IDR0_ST_LEVEL(idr0) == SMMU_IDR0_ST_LEVEL_2 ?
	    "two-level" : "linear",
	    SMMU_IDR1_CMDQS(idr1), SMMU_IDR1_EVENTQS(idr1));
	dev_err(sc->smmu_dip, CE_CONT, "?features:%s%s%s%s%s%s%s%s%s%s\n",
	    (idr0 & SMMU_IDR0_S1P) ? " stage1" : "",
	    (idr0 & SMMU_IDR0_S2P) ? " stage2" : "",
	    (sc->smmu_flags & SMMU_F_COHERENT) ? " coherent" : "",
	    !(idr0 & SMMU_IDR0_ATS) ? "" :
	    (idr0 & SMMU_IDR0_NS1ATS) ? " ats" : " ats split-stage-ats",
	    (idr0 & SMMU_IDR0_PRI) ? " pri" : "",
	    (idr0 & SMMU_IDR0_MSI) ? " msi" : "",
	    (idr0 & SMMU_IDR0_HYP) ? " hyp" : "",
	    (idr0 & SMMU_IDR0_ASID16) ? " asid16" : "",
	    (idr0 & SMMU_IDR0_VMID16) ? " vmid16" : "",
	    (sc->smmu_idr3 & SMMU_IDR3_RIL) ? " range-invalidate" : "");
	dev_err(sc->smmu_dip, CE_CONT, "?firmware state: CR0 0x%x GBPA 0x%x\n",
	    sc->smmu_fw_cr0, sc->smmu_fw_gbpa);

	for (const acpidev_iort_stream_t *st = sc->smmu_iort->aiu_streams;
	    st != NULL; st = st->ais_next) {
		for (uint_t i = 0; i < st->ais_nrmr; i++) {
			dev_err(sc->smmu_dip, CE_CONT, "?streams 0x%x-0x%x: "
			    "reserved memory 0x%" PRIx64 "-0x%" PRIx64
			    ", flags 0x%x\n", st->ais_sid_first,
			    st->ais_sid_last, st->ais_rmr[i].airm_base,
			    st->ais_rmr[i].airm_base +
			    st->ais_rmr[i].airm_len - 1, st->ais_rmr_flags);
		}
	}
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

static int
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
 * Return an SMMU that this driver enabled to the firmware: disabled, with
 * the GBPA value it was handed over with.  This runs with the system
 * shutting down, so it takes no locks and gives up at the first register
 * update that is not acknowledged, which leaves GBPA at abort.
 */
static int
smmu_quiesce(dev_info_t *dip)
{
	smmu_t *sc = ddi_get_driver_private(dip);
	uint32_t cr0;

	if (sc == NULL || !(sc->smmu_flags & SMMU_F_ENABLED) ||
	    sc->smmu_wedged) {
		return (DDI_SUCCESS);
	}

	smmu_write32(sc, SMMU_IRQ_CTRL, 0);
	if (smmu_wait32(sc, SMMU_IRQ_CTRLACK, UINT32_MAX, 0) != 0)
		return (DDI_FAILURE);

	cr0 = sc->smmu_cr0 & ~SMMU_CR0_SMMUEN;
	smmu_write32(sc, SMMU_CR0, cr0);
	if (smmu_wait32(sc, SMMU_CR0ACK, UINT32_MAX, cr0) != 0)
		return (DDI_FAILURE);

	cr0 &= SMMU_CR0_ATSCHK;
	smmu_write32(sc, SMMU_CR0, cr0);
	if (smmu_wait32(sc, SMMU_CR0ACK, UINT32_MAX, cr0) != 0)
		return (DDI_FAILURE);

	smmu_write32(sc, SMMU_CR0, 0);
	if (smmu_wait32(sc, SMMU_CR0ACK, UINT32_MAX, 0) != 0 ||
	    smmu_gbpa_update(sc, sc->smmu_fw_gbpa) != 0) {
		return (DDI_FAILURE);
	}

	return (DDI_SUCCESS);
}

static boolean_t
smmu_mdboot(void *arg, int code __unused)
{
	smmu_t *sc = arg;

	if (panicstr == NULL)
		(void) smmu_quiesce(sc->smmu_dip);

	return (B_TRUE);
}

static int
smmu_attach(dev_info_t *dip, ddi_attach_cmd_t cmd)
{
	ddi_device_acc_attr_t reg_attr = {
		.devacc_attr_version = DDI_DEVICE_ATTR_V0,
		.devacc_attr_endian_flags = DDI_STRUCTURE_LE_ACC,
		.devacc_attr_dataorder = DDI_STRICTORDER_ACC
	};
	const acpidev_iort_smmu_t *iort;
	off_t regsize;
	char name[32];
	smmu_t *sc;

	if (cmd != DDI_ATTACH)
		return (DDI_FAILURE);

	if ((iort = acpidev_iort_smmu_lookup(dip)) == NULL) {
		dev_err(dip, CE_WARN, "no IORT SMMUv3 node for this device");
		return (DDI_FAILURE);
	}

	if (ddi_dev_regsize(dip, 0, &regsize) != DDI_SUCCESS ||
	    regsize < SMMU_REG_SIZE) {
		dev_err(dip, CE_WARN, "missing or short register property");
		return (DDI_FAILURE);
	}

	sc = kmem_zalloc(sizeof (*sc), KM_SLEEP);
	sc->smmu_dip = dip;
	sc->smmu_iort = iort;

	if (ddi_regs_map_setup(dip, 0, &sc->smmu_regs, 0, SMMU_REG_SIZE,
	    &reg_attr, &sc->smmu_regh) != DDI_SUCCESS) {
		dev_err(dip, CE_WARN, "failed to map registers");
		kmem_free(sc, sizeof (*sc));
		return (DDI_FAILURE);
	}

	mutex_init(&sc->smmu_strtab_lock, NULL, MUTEX_DRIVER, NULL);
	mutex_init(&sc->smmu_cmdq_lock, NULL, MUTEX_DRIVER, NULL);

	smmu_identify(sc);

	(void) snprintf(name, sizeof (name), "smmu%d_asids",
	    ddi_get_instance(dip));
	sc->smmu_asids = id_space_create(name, 1,
	    (sc->smmu_idr0 & SMMU_IDR0_ASID16) ? UINT16_MAX + 1 :
	    UINT8_MAX + 1);

	if (!smmu_enable_wanted(sc)) {
		dev_err(dip, CE_CONT, "?not selected by smmu_enable: the "
		    "SMMU is left as the firmware configured it\n");
	} else {
		(void) smmu_bringup(sc);
	}

	ddi_set_driver_private(dip, sc);
	(void) callb_add(smmu_mdboot, sc, CB_CL_MDBOOT, "smmu");
	mutex_enter(&smmu_list_lock);
	list_insert_tail(&smmu_list, sc);
	mutex_exit(&smmu_list_lock);

	ddi_report_dev(dip);
	return (DDI_SUCCESS);
}

static int
smmu_detach(dev_info_t *dip __unused, ddi_detach_cmd_t cmd __unused)
{
	return (DDI_FAILURE);
}

/*
 * Find the SMMU that a PCI function is behind and its StreamID there.
 * Returns ENOENT if the IORT routes the function to no SMMUv3 and ENXIO if
 * that SMMU has not attached.
 */
int
smmu_pci_lookup(uint32_t seg, uint8_t bus, uint8_t dev, uint8_t func,
    smmu_t **scp, uint32_t *sidp)
{
	dev_info_t *dip;
	uint32_t sid;
	smmu_t *sc;

	if (dev >= PCI_MAX_DEVICES || func >= PCI_MAX_FUNCTIONS)
		return (EINVAL);

	if (!acpidev_iort_pci_stream(seg, (uint16_t)bus << 8 | dev << 3 | func,
	    &dip, &sid)) {
		return (ENOENT);
	}

	mutex_enter(&smmu_list_lock);
	for (sc = list_head(&smmu_list); sc != NULL;
	    sc = list_next(&smmu_list, sc)) {
		if (sc->smmu_dip == dip)
			break;
	}
	mutex_exit(&smmu_list_lock);

	if (sc == NULL)
		return (ENXIO);

	*scp = sc;
	*sidp = sid;
	return (0);
}

static struct dev_ops smmu_dev_ops = {
	.devo_rev = DEVO_REV,
	.devo_refcnt = 0,
	.devo_getinfo = ddi_no_info,
	.devo_identify = nulldev,
	.devo_probe = nulldev,
	.devo_attach = smmu_attach,
	.devo_detach = smmu_detach,
	.devo_reset = nodev,
	.devo_cb_ops = NULL,
	.devo_bus_ops = NULL,
	.devo_power = NULL,
	.devo_quiesce = smmu_quiesce
};

static struct modldrv smmu_modldrv = {
	.drv_modops = &mod_driverops,
	.drv_linkinfo = "Arm SMMUv3",
	.drv_dev_ops = &smmu_dev_ops
};

static struct modlinkage smmu_modlinkage = {
	.ml_rev = MODREV_1,
	.ml_linkage = { &smmu_modldrv, NULL }
};

int
_init(void)
{
	int err;

	mutex_init(&smmu_list_lock, NULL, MUTEX_DRIVER, NULL);
	list_create(&smmu_list, sizeof (smmu_t), offsetof(smmu_t, smmu_node));

	if ((err = mod_install(&smmu_modlinkage)) != 0) {
		list_destroy(&smmu_list);
		mutex_destroy(&smmu_list_lock);
	}

	return (err);
}

int
_fini(void)
{
	return (EBUSY);
}

int
_info(struct modinfo *modinfop)
{
	return (mod_info(&smmu_modlinkage, modinfop));
}
