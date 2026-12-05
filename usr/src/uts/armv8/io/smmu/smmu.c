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
 * One instance attaches to each SMMUv3 node of the ACPI IORT.  When
 * enabled, it takes the SMMU over from the firmware with a stream table in
 * which every StreamID that the IORT routes to the SMMU (PCI requester IDs,
 * named components and reserved memory range nodes) bypasses translation
 * and every other StreamID is invalid.  The functions that smmu_stage1
 * names are the exception: they are translated (smmu_dev.c, smmu_dma.c)
 * and never bypass.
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
 * smmu_stage1 and smmu_ats (boot properties) are described in smmu_dev.c.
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
 * - ATS translation requests are refused (STE.EATS is 0) except for a
 *   stream that smmu_ats turned ATS on for.  Where ATS is implemented,
 *   CR0.ATSCHK makes the SMMU refuse transactions that claim to be
 *   translated already from every other stream.
 * - An SMMU that is not cache coherent, has preset tables or queues, or
 *   lacks wired event and global error interrupts is not enabled.  The
 *   COHACC flag of the IORT decides coherency, not IDR0.
 * - The stream table covers only the StreamID bits that the IORT uses: a
 *   two-level table with an 8 bit split when that is more than 8 bits and
 *   the SMMU has two-level tables, a linear table otherwise.
 * - An enabled SMMU is never detached.  On an orderly reboot, halt or
 *   power off (a CB_CL_MDBOOT callback, which mdboot() runs before it
 *   resets the system; devo_quiesce does the same) it is disabled with
 *   GBPA at abort, so no stream reaches memory from then on.  Functions
 *   with ATS on are first told to turn it off and to drop the translations
 *   they hold.  Restoring the
 *   firmware's GBPA would give every device physical access again while
 *   other CPUs and devices are still running.  The cost is that firmware
 *   has to reset or reprogram the SMMU before it uses a device behind it;
 *   the Spark's resets it.  Nothing is done in the panic path: the SMMU
 *   stays enabled.
 *
 * Locking
 *
 * smmu_strtab_lock protects stream table entries and the attachments.
 * smmu_cmdq_lock protects the command queue; a thread that waits for its
 * commands to complete drops it between polls.  A domain's sd_lock protects
 * its page tables and mappings; it may be taken with smmu_strtab_lock held
 * and is not held while commands are issued.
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

int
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

int
smmu_dma_alloc(smmu_t *sc, size_t size, size_t align, smmu_dma_t *dma)
{
	return (smmu_dma_alloc_flags(sc, size, align, dma, B_TRUE));
}

int
smmu_dma_alloc_flags(smmu_t *sc, size_t size, size_t align, smmu_dma_t *dma,
    boolean_t sleep)
{
	int (*waitfp)(caddr_t) = sleep ? DDI_DMA_SLEEP : DDI_DMA_DONTWAIT;
	ddi_dma_attr_t dma_attr = {
		.dma_attr_version = DMA_ATTR_V0,
		.dma_attr_addr_lo = 0,
		.dma_attr_addr_hi = (1ULL << sc->smmu_pa_bits) - 1,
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

	if (ddi_dma_alloc_handle(sc->smmu_dip, &dma_attr, waitfp, NULL,
	    &dma->sd_dmah) != DDI_SUCCESS) {
		goto fail;
	}

	if (ddi_dma_mem_alloc(dma->sd_dmah, size, &acc_attr,
	    DDI_DMA_CONSISTENT, waitfp, NULL, &dma->sd_va, &real_size,
	    &dma->sd_acch) != DDI_SUCCESS) {
		goto fail_handle;
	}

	bzero(dma->sd_va, real_size);

	if (ddi_dma_addr_bind_handle(dma->sd_dmah, NULL, dma->sd_va,
	    real_size, DDI_DMA_RDWR | DDI_DMA_CONSISTENT, waitfp, NULL,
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

	/* Table and descriptor address fields here are 48 bits wide. */
	sc->smmu_pa_bits = MIN(sc->smmu_oas, 48);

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

static int
smmu_devo_quiesce(dev_info_t *dip)
{
	smmu_t *sc = ddi_get_driver_private(dip);

	return (sc == NULL ? DDI_SUCCESS : smmu_quiesce(sc));
}

static boolean_t
smmu_mdboot(void *arg, int code __unused)
{
	(void) smmu_quiesce(arg);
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

	smmu_strtab_init(sc);
	mutex_init(&sc->smmu_cmdq_lock, NULL, MUTEX_DRIVER, NULL);
	list_create(&sc->smmu_cmdq_batches, sizeof (smmu_batch_t),
	    offsetof(smmu_batch_t, sb_node));

	smmu_identify(sc);

	(void) snprintf(name, sizeof (name), "smmu%d_asids",
	    ddi_get_instance(dip));
	sc->smmu_asids = id_space_create(name, 1,
	    (sc->smmu_idr0 & SMMU_IDR0_ASID16) ? UINT16_MAX + 1 :
	    UINT8_MAX + 1);

	if (!smmu_dev_config_ok()) {
		dev_err(dip, CE_WARN, "smmu_stage1 is malformed: the SMMU is "
		    "left as the firmware configured it");
	} else if (!smmu_enable_wanted(sc)) {
		dev_err(dip, CE_CONT, "?not selected by smmu_enable: the "
		    "SMMU is left as the firmware configured it\n");
	} else {
		(void) smmu_bringup(sc);
	}
	smmu_dev_init(sc);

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
	.devo_quiesce = smmu_devo_quiesce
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
	smmu_dev_parse();

	if ((err = mod_install(&smmu_modlinkage)) != 0) {
		list_destroy(&smmu_list);
		mutex_destroy(&smmu_list_lock);
	} else {
		smmu_dma_init();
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
