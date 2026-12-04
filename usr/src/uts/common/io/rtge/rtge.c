/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2019, 2020, 2023-2025 Kevin Lo <kevlo@openbsd.org>
 * Copyright (c) 2025 Adrian Chadd <adrian@FreeBSD.org>
 * Copyright 2026 Edgecast Cloud LLC.
 *
 * Hardware programming portions from Realtek Semiconductor.
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * rtge: GLDv3 driver for the Realtek RTL8125, RTL8126 and RTL8127 PCIe
 * Ethernet controllers, ported from FreeBSD's rge(4).
 *
 * The chip programming in if_rge_hw.c is shared with FreeBSD. This file
 * replaces FreeBSD's if_rge.c. It uses one TX and one RX ring, one interrupt
 * vector, and copies every frame between an mblk and a preallocated DMA
 * buffer. sc_mtx protects all driver and chip state.
 */

#include <sys/modctl.h>
#include <sys/conf.h>
#include <sys/devops.h>
#include <sys/stream.h>
#include <sys/strsun.h>
#include <sys/strsubr.h>
#include <sys/atomic.h>
#include <sys/random.h>
#include <sys/varargs.h>
#include <sys/pci.h>

#include "rtge_compat.h"
#include "if_rgereg.h"
#include "if_rgevar.h"
#include "if_rge_hw.h"

#define	RTGE_BUF_SIZE		2048
#define	RTGE_MIN_FRAME		ETHERMIN
#define	RTGE_R25_MIN_FRAME	175
#define	RTGE_MAX_FRAME		(sizeof (struct ether_vlan_header) + ETHERMTU)
#define	RTGE_RX_LIMIT		256
#define	RTGE_WATCHDOG_SECS	5
#define	RTGE_INTR_WAIT_SECS	3
#define	RTGE_RETRY_SECS		10

/* Missing from if_rgereg.h; the value is from OpenBSD's copy. */
#define	RTGE_INT_CFG0_AUTO_CLEAR_IMR	0x20
#define	RTGE_REG_MINSIZE	(RGE_EEE_TXIDLE_TIMER + sizeof (uint16_t))

#define	RTGE_ATTACH_CFG		0x0001
#define	RTGE_ATTACH_REGS	0x0002
#define	RTGE_ATTACH_INTR_ALLOC	0x0004
#define	RTGE_ATTACH_MUTEX	0x0008
#define	RTGE_ATTACH_DMA		0x0010
#define	RTGE_ATTACH_INTR_HDLR	0x0020
#define	RTGE_ATTACH_INTR_EN	0x0040
#define	RTGE_ATTACH_PERIODIC	0x0080

CTASSERT(sizeof (struct rge_tx_desc) == 32);
CTASSERT(sizeof (struct rge_rx_desc) == 32);
CTASSERT(RTGE_BUF_SIZE <= RGE_RDCMDSTS_FRAGLEN);
CTASSERT(RTGE_MAX_FRAME + ETHERFCSL <= RTGE_BUF_SIZE);
CTASSERT(RTGE_R25_MIN_FRAME <= RTGE_BUF_SIZE);

/*
 * Interrupt types the driver may use, tried in the order MSI-X, MSI, FIXED.
 * FreeBSD only uses MSI; set this to DDI_INTR_TYPE_MSI in /etc/system to
 * match it.
 */
int rtge_intr_types = DDI_INTR_TYPE_MSIX | DDI_INTR_TYPE_MSI |
    DDI_INTR_TYPE_FIXED;

static const struct rtge_chip {
	uint32_t		rc_hwrev;
	enum rge_mac_type	rc_type;
	const char		*rc_name;
} rtge_chips[] = {
	{ 0x60900000, MAC_R25, "RTL8125" },
	{ 0x64100000, MAC_R25B, "RTL8125B" },
	{ 0x64900000, MAC_R26_1, "RTL8126_1" },
	{ 0x64a00000, MAC_R26_2, "RTL8126_2" },
	{ 0x68800000, MAC_R25D_1, "RTL8125D_1" },
	{ 0x68900000, MAC_R25D_2, "RTL8125D_2" },
	{ 0x6c900000, MAC_R27, "RTL8127" }
};

static const uint8_t rtge_broadcast[ETHERADDRL] = {
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff
};

static const ddi_dma_attr_t rtge_dma_attr = {
	.dma_attr_version = DMA_ATTR_V0,
	.dma_attr_addr_lo = 0,
	.dma_attr_addr_hi = UINT64_MAX,
	.dma_attr_count_max = UINT32_MAX,
	.dma_attr_align = 1,
	.dma_attr_burstsizes = 0xfff,
	.dma_attr_minxfer = 1,
	.dma_attr_maxxfer = UINT32_MAX,
	.dma_attr_seg = UINT64_MAX,
	.dma_attr_sgllen = 1,
	.dma_attr_granular = 1,
	.dma_attr_flags = 0
};

static const ddi_device_acc_attr_t rtge_reg_acc_attr = {
	.devacc_attr_version = DDI_DEVICE_ATTR_V1,
	.devacc_attr_endian_flags = DDI_STRUCTURE_LE_ACC,
	.devacc_attr_dataorder = DDI_STRICTORDER_ACC,
	.devacc_attr_access = DDI_DEFAULT_ACC
};

static const ddi_device_acc_attr_t rtge_dma_acc_attr = {
	.devacc_attr_version = DDI_DEVICE_ATTR_V1,
	.devacc_attr_endian_flags = DDI_NEVERSWAP_ACC,
	.devacc_attr_dataorder = DDI_STRICTORDER_ACC,
	.devacc_attr_access = DDI_DEFAULT_ACC
};

void
rtge_log(struct rge_softc *sc, int level, const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	size_t len;

	if (sc->sc_quiesced)
		return;

	va_start(ap, fmt);
	(void) vsnprintf(buf, sizeof (buf), fmt, ap);
	va_end(ap);

	/* The shared FreeBSD code terminates its messages with a newline. */
	len = strlen(buf);
	while (len > 0 && buf[len - 1] == '\n')
		buf[--len] = '\0';

	dev_err(sc->sc_dip, level, "%s", buf);
}

static const char *
rtge_intr_type_name(int type)
{
	switch (type) {
	case DDI_INTR_TYPE_MSIX:
		return ("MSI-X");
	case DDI_INTR_TYPE_MSI:
		return ("MSI");
	default:
		return ("fixed");
	}
}

static void
rtge_dma_free(struct rtge_dma *d)
{
	if (d->rd_bound)
		(void) ddi_dma_unbind_handle(d->rd_dmah);
	if (d->rd_acch != NULL)
		ddi_dma_mem_free(&d->rd_acch);
	if (d->rd_dmah != NULL)
		ddi_dma_free_handle(&d->rd_dmah);
	bzero(d, sizeof (*d));
}

static int
rtge_dma_alloc(struct rge_softc *sc, struct rtge_dma *d, size_t size,
    uint64_t align, uint_t memflags, uint_t dir)
{
	ddi_dma_attr_t attr = rtge_dma_attr;
	ddi_dma_cookie_t cookie;
	uint_t ncookies;
	size_t real;

	bzero(d, sizeof (*d));
	attr.dma_attr_align = align;

	if (ddi_dma_alloc_handle(sc->sc_dip, &attr, DDI_DMA_SLEEP, NULL,
	    &d->rd_dmah) != DDI_SUCCESS) {
		d->rd_dmah = NULL;
		return (DDI_FAILURE);
	}

	if (ddi_dma_mem_alloc(d->rd_dmah, size, &rtge_dma_acc_attr, memflags,
	    DDI_DMA_SLEEP, NULL, &d->rd_va, &real, &d->rd_acch) !=
	    DDI_SUCCESS) {
		d->rd_acch = NULL;
		rtge_dma_free(d);
		return (DDI_FAILURE);
	}
	bzero(d->rd_va, real);

	if (ddi_dma_addr_bind_handle(d->rd_dmah, NULL, d->rd_va, size,
	    dir | memflags, DDI_DMA_SLEEP, NULL, &cookie, &ncookies) !=
	    DDI_DMA_MAPPED) {
		rtge_dma_free(d);
		return (DDI_FAILURE);
	}
	d->rd_bound = B_TRUE;

	if (ncookies != 1) {
		rtge_dma_free(d);
		return (DDI_FAILURE);
	}
	d->rd_pa = cookie.dmac_laddress;

	return (DDI_SUCCESS);
}

static void
rtge_freemem(struct rge_softc *sc)
{
	uint_t i;

	for (i = 0; i < RGE_TX_LIST_CNT; i++)
		rtge_dma_free(&sc->sc_tx_buf[i]);
	for (i = 0; i < RGE_RX_LIST_CNT; i++)
		rtge_dma_free(&sc->sc_rx_buf[i]);
	rtge_dma_free(&sc->sc_tx_ring);
	rtge_dma_free(&sc->sc_rx_ring);
	sc->sc_tx_list = NULL;
	sc->sc_rx_list = NULL;
}

static int
rtge_allocmem(struct rge_softc *sc)
{
	uint_t i;

	if (rtge_dma_alloc(sc, &sc->sc_tx_ring, RGE_TX_LIST_SZ, RGE_ALIGN,
	    DDI_DMA_CONSISTENT, DDI_DMA_RDWR) != DDI_SUCCESS) {
		rtge_log(sc, CE_WARN, "failed to allocate the TX ring");
		goto fail;
	}
	sc->sc_tx_list = (void *)sc->sc_tx_ring.rd_va;

	if (rtge_dma_alloc(sc, &sc->sc_rx_ring, RGE_RX_LIST_SZ, RGE_ALIGN,
	    DDI_DMA_CONSISTENT, DDI_DMA_RDWR) != DDI_SUCCESS) {
		rtge_log(sc, CE_WARN, "failed to allocate the RX ring");
		goto fail;
	}
	sc->sc_rx_list = (void *)sc->sc_rx_ring.rd_va;

	/*
	 * Each buffer is aligned to its own size so that it cannot cross a
	 * page boundary and always binds to a single cookie.
	 */
	for (i = 0; i < RGE_TX_LIST_CNT; i++) {
		if (rtge_dma_alloc(sc, &sc->sc_tx_buf[i], RTGE_BUF_SIZE,
		    RTGE_BUF_SIZE, DDI_DMA_STREAMING, DDI_DMA_WRITE) !=
		    DDI_SUCCESS) {
			rtge_log(sc, CE_WARN, "failed to allocate TX buffer "
			    "%u", i);
			goto fail;
		}
	}

	for (i = 0; i < RGE_RX_LIST_CNT; i++) {
		if (rtge_dma_alloc(sc, &sc->sc_rx_buf[i], RTGE_BUF_SIZE,
		    RTGE_BUF_SIZE, DDI_DMA_STREAMING, DDI_DMA_READ) !=
		    DDI_SUCCESS) {
			rtge_log(sc, CE_WARN, "failed to allocate RX buffer "
			    "%u", i);
			goto fail;
		}
	}

	return (DDI_SUCCESS);

fail:
	rtge_freemem(sc);
	return (DDI_FAILURE);
}

static void
rtge_tx_desc_sync(struct rge_softc *sc, uint_t idx, uint_t dir)
{
	(void) ddi_dma_sync(sc->sc_tx_ring.rd_dmah,
	    idx * sizeof (struct rge_tx_desc), sizeof (struct rge_tx_desc),
	    dir);
}

static void
rtge_rx_desc_sync(struct rge_softc *sc, uint_t idx, uint_t dir)
{
	(void) ddi_dma_sync(sc->sc_rx_ring.rd_dmah,
	    idx * sizeof (struct rge_rx_desc), sizeof (struct rge_rx_desc),
	    dir);
}

/*
 * Hand RX descriptor idx and its buffer to the chip. The chip overwrites the
 * buffer address when it completes a descriptor, so every field is rewritten.
 */
static void
rtge_rx_desc_arm(struct rge_softc *sc, uint_t idx)
{
	struct rge_rx_desc *r = &sc->sc_rx_list[idx];
	struct rtge_dma *buf = &sc->sc_rx_buf[idx];
	uint32_t cmdsts;

	(void) ddi_dma_sync(buf->rd_dmah, 0, RTGE_BUF_SIZE,
	    DDI_DMA_SYNC_FORDEV);

	cmdsts = RTGE_BUF_SIZE;
	if (idx == RGE_RX_LIST_CNT - 1)
		cmdsts |= RGE_RDCMDSTS_EOR;

	r->hi_qword1.rx_qword4.rge_cmdsts = htole32(cmdsts);
	r->hi_qword1.rx_qword4.rge_extsts = htole32(0);
	r->hi_qword0.rge_addr = htole64(buf->rd_pa);
	membar_producer();

	cmdsts |= RGE_RDCMDSTS_OWN;
	r->hi_qword1.rx_qword4.rge_cmdsts = htole32(cmdsts);
	membar_producer();

	rtge_rx_desc_sync(sc, idx, DDI_DMA_SYNC_FORDEV);
}

static void
rtge_rx_list_init(struct rge_softc *sc)
{
	uint_t i;

	RGE_ASSERT_LOCKED(sc);

	bzero(sc->sc_rx_list, RGE_RX_LIST_SZ);
	for (i = 0; i < RGE_RX_LIST_CNT; i++)
		rtge_rx_desc_arm(sc, i);
	sc->sc_rx_next = 0;
}

static void
rtge_tx_list_init(struct rge_softc *sc)
{
	RGE_ASSERT_LOCKED(sc);

	bzero(sc->sc_tx_list, RGE_TX_LIST_SZ);
	sc->sc_tx_list[RGE_TX_LIST_CNT - 1].rge_cmdsts =
	    htole32(RGE_TDCMDSTS_EOR);
	membar_producer();
	(void) ddi_dma_sync(sc->sc_tx_ring.rd_dmah, 0, RGE_TX_LIST_SZ,
	    DDI_DMA_SYNC_FORDEV);

	sc->sc_tx_prod = sc->sc_tx_cons = 0;
}

/*
 * Copy the frame in RX descriptor idx into a new mblk. Returns NULL if the
 * frame is bad or no mblk is available; the caller rearms the descriptor
 * either way.
 */
static mblk_t *
rtge_rx_frame(struct rge_softc *sc, uint_t idx, uint32_t rxstat)
{
	struct rtge_dma *buf = &sc->sc_rx_buf[idx];
	struct ether_header *eh;
	size_t len;
	mblk_t *mp;

	/*
	 * A frame that spans descriptors is larger than a buffer, which is
	 * larger than the biggest frame this driver accepts.
	 */
	if ((rxstat & (RGE_RDCMDSTS_SOF | RGE_RDCMDSTS_EOF)) !=
	    (RGE_RDCMDSTS_SOF | RGE_RDCMDSTS_EOF)) {
		if ((rxstat & RGE_RDCMDSTS_SOF) != 0) {
			sc->sc_stats.rs_toolong++;
			sc->sc_stats.rs_ierrors++;
		}
		return (NULL);
	}

	if ((rxstat & RGE_RDCMDSTS_RXERRSUM) != 0) {
		sc->sc_stats.rs_ierrors++;
		return (NULL);
	}

	len = rxstat & RGE_RDCMDSTS_FRAGLEN;
	if (len < sizeof (struct ether_header) + ETHERFCSL ||
	    len > RTGE_BUF_SIZE) {
		sc->sc_stats.rs_ierrors++;
		return (NULL);
	}
	len -= ETHERFCSL;
	if (len > RTGE_MAX_FRAME) {
		sc->sc_stats.rs_toolong++;
		sc->sc_stats.rs_ierrors++;
		return (NULL);
	}

	/* The extra two bytes align the IP header. */
	mp = allocb(len + 2, BPRI_MED);
	if (mp == NULL) {
		sc->sc_stats.rs_norcvbuf++;
		return (NULL);
	}
	mp->b_rptr += 2;

	(void) ddi_dma_sync(buf->rd_dmah, 0, len, DDI_DMA_SYNC_FORKERNEL);
	bcopy(buf->rd_va, mp->b_rptr, len);
	mp->b_wptr = mp->b_rptr + len;

	eh = (void *)mp->b_rptr;
	if ((eh->ether_dhost.ether_addr_octet[0] & 0x01) != 0) {
		if (bcmp(&eh->ether_dhost, rtge_broadcast, ETHERADDRL) == 0)
			sc->sc_stats.rs_brdcstrcv++;
		else
			sc->sc_stats.rs_multircv++;
	}
	sc->sc_stats.rs_ipackets++;
	sc->sc_stats.rs_rbytes += len;

	return (mp);
}

/*
 * Returns nonzero if any descriptor was processed. Received frames are
 * appended at *tailp for the caller to pass to mac_rx() after it drops the
 * lock.
 */
static int
rtge_rxeof(struct rge_softc *sc, mblk_t ***tailp)
{
	struct rge_rx_desc *r;
	uint32_t rxstat;
	uint_t idx, n;
	mblk_t *mp;

	RGE_ASSERT_LOCKED(sc);

	idx = sc->sc_rx_next;
	for (n = 0; n < RTGE_RX_LIMIT; n++) {
		r = &sc->sc_rx_list[idx];

		rtge_rx_desc_sync(sc, idx, DDI_DMA_SYNC_FORKERNEL);
		rxstat = le32toh(r->hi_qword1.rx_qword4.rge_cmdsts);
		if ((rxstat & RGE_RDCMDSTS_OWN) != 0)
			break;
		membar_consumer();

		mp = rtge_rx_frame(sc, idx, rxstat);
		if (mp != NULL) {
			**tailp = mp;
			*tailp = &mp->b_next;
		}

		rtge_rx_desc_arm(sc, idx);
		idx = RGE_NEXT_RX_DESC(idx);
	}
	sc->sc_rx_next = idx;

	return (n != 0);
}

/*
 * Returns nonzero if a descriptor was reclaimed or the chip still owns
 * queued descriptors, which keeps the moderation timer polling while
 * transmits are outstanding.
 */
static int
rtge_txeof(struct rge_softc *sc, boolean_t *updatep)
{
	boolean_t pending = B_FALSE;
	uint32_t txstat;
	uint_t idx, freed = 0;

	RGE_ASSERT_LOCKED(sc);

	idx = sc->sc_tx_cons;
	while (idx != sc->sc_tx_prod) {
		rtge_tx_desc_sync(sc, idx, DDI_DMA_SYNC_FORKERNEL);
		txstat = le32toh(sc->sc_tx_list[idx].rge_cmdsts);
		if ((txstat & RGE_TDCMDSTS_OWN) != 0) {
			pending = B_TRUE;
			break;
		}

		if ((txstat &
		    (RGE_TDCMDSTS_EXCESSCOLL | RGE_TDCMDSTS_COLL)) != 0)
			sc->sc_stats.rs_collisions++;
		if ((txstat & RGE_TDCMDSTS_TXERR) != 0) {
			sc->sc_stats.rs_oerrors++;
		} else {
			sc->sc_stats.rs_opackets++;
			sc->sc_stats.rs_obytes += sc->sc_tx_len[idx];
		}

		idx = RGE_NEXT_TX_DESC(idx);
		freed++;
	}

	if (freed == 0)
		return (pending ? 1 : 0);

	sc->sc_tx_cons = idx;
	sc->sc_watchdog = pending ? RTGE_WATCHDOG_SECS : 0;

	if (sc->sc_tx_blocked) {
		sc->sc_tx_blocked = B_FALSE;
		*updatep = B_TRUE;
	}

	return (1);
}

/*
 * Copy mp into the next TX slot and give the descriptor to the chip. Returns
 * B_FALSE, leaving mp untouched, if the ring is full. Otherwise mp is
 * consumed.
 */
static boolean_t
rtge_encap(struct rge_softc *sc, mblk_t *mp)
{
	struct rge_tx_desc *d;
	struct rtge_dma *buf;
	uint32_t cmdsts;
	uint_t idx;
	size_t len, minlen;
	uint8_t *dst;

	RGE_ASSERT_LOCKED(sc);

	len = msgsize(mp);
	if (len > RTGE_MAX_FRAME) {
		sc->sc_stats.rs_oerrors++;
		freemsg(mp);
		return (B_TRUE);
	}

	/* One slot stays empty so that prod == cons only when idle. */
	idx = sc->sc_tx_prod;
	if (RGE_NEXT_TX_DESC(idx) == sc->sc_tx_cons)
		return (B_FALSE);

	/*
	 * The RTL8125 and RTL8125B hang on a UDP frame for port 319 or 320
	 * that carries fewer than 47 bytes after the IP header. OpenBSD and
	 * Linux pad exactly those frames. Padding every frame short enough
	 * to be one of them has the same effect without parsing headers.
	 */
	minlen = RTGE_MIN_FRAME;
	if (sc->rge_type == MAC_R25 || sc->rge_type == MAC_R25B)
		minlen = RTGE_R25_MIN_FRAME;

	buf = &sc->sc_tx_buf[idx];
	mcopymsg(mp, buf->rd_va);
	if (len < minlen) {
		bzero(buf->rd_va + len, minlen - len);
		len = minlen;
	}
	(void) ddi_dma_sync(buf->rd_dmah, 0, len, DDI_DMA_SYNC_FORDEV);

	dst = (uint8_t *)buf->rd_va;
	if ((dst[0] & 0x01) != 0) {
		if (bcmp(dst, rtge_broadcast, ETHERADDRL) == 0)
			sc->sc_stats.rs_brdcstxmt++;
		else
			sc->sc_stats.rs_multixmt++;
	}
	sc->sc_tx_len[idx] = (uint16_t)len;

	cmdsts = RGE_TDCMDSTS_OWN | RGE_TDCMDSTS_SOF | RGE_TDCMDSTS_EOF |
	    (uint32_t)len;
	if (idx == RGE_TX_LIST_CNT - 1)
		cmdsts |= RGE_TDCMDSTS_EOR;

	d = &sc->sc_tx_list[idx];
	d->rge_addr = htole64(buf->rd_pa);
	d->rge_extsts = htole32(0);
	membar_producer();
	d->rge_cmdsts = htole32(cmdsts);
	membar_producer();
	rtge_tx_desc_sync(sc, idx, DDI_DMA_SYNC_FORDEV);

	sc->sc_tx_prod = RGE_NEXT_TX_DESC(idx);

	return (B_TRUE);
}

static mblk_t *
rtge_m_tx(void *arg, mblk_t *mp)
{
	struct rge_softc *sc = arg;
	boolean_t queued = B_FALSE;
	mblk_t *next;

	RGE_LOCK(sc);

	/*
	 * Frames queued while the link is down would sit in the ring and
	 * trip the watchdog, whose chip reset restarts autonegotiation.
	 */
	if (!sc->sc_running || sc->sc_need_reset ||
	    sc->sc_link != LINK_STATE_UP) {
		RGE_UNLOCK(sc);
		freemsgchain(mp);
		return (NULL);
	}

	while (mp != NULL) {
		next = mp->b_next;
		mp->b_next = NULL;

		if (!rtge_encap(sc, mp)) {
			mp->b_next = next;
			sc->sc_tx_blocked = B_TRUE;
			break;
		}

		queued = B_TRUE;
		mp = next;
	}

	if (queued && sc->sc_tx_prod != sc->sc_tx_cons) {
		/* rtge_txeof() rearms the watchdog as descriptors complete. */
		if (sc->sc_watchdog == 0)
			sc->sc_watchdog = RTGE_WATCHDOG_SECS;
		RGE_WRITE_2(sc, RGE_TXSTART, RGE_TXSTART_START);
	}

	RGE_UNLOCK(sc);

	return (mp);
}

/*
 * Record the link state. rtge_link_notify() reports it to MAC.
 */
static void
rtge_link_set(struct rge_softc *sc, link_state_t link, uint64_t speed,
    link_duplex_t duplex, mac_ether_media_t media)
{
	RGE_ASSERT_LOCKED(sc);

	if (sc->sc_link == link && sc->sc_speed == speed &&
	    sc->sc_duplex == duplex)
		return;

	sc->sc_link = link;
	sc->sc_speed = speed;
	sc->sc_duplex = duplex;
	sc->sc_media = media;

	if (link == LINK_STATE_UP) {
		cmn_err(CE_CONT, "%s%d: link up, %u Mbps, %s duplex\n",
		    ddi_driver_name(sc->sc_dip), ddi_get_instance(sc->sc_dip),
		    (uint_t)(speed / 1000000),
		    duplex == LINK_DUPLEX_FULL ? "full" : "half");
	}
}

/*
 * Report link state changes to MAC. mac_link_update() must be called without
 * sc_mtx, so the lock is dropped around it. Only one thread reports at a
 * time, which keeps the reports in order; it loops until MAC has the current
 * state.
 */
static void
rtge_link_notify(struct rge_softc *sc)
{
	link_state_t link;

	RGE_ASSERT_LOCKED(sc);

	if (sc->sc_link_notifying)
		return;

	sc->sc_link_notifying = B_TRUE;
	while (sc->sc_link_sent != sc->sc_link) {
		link = sc->sc_link;
		sc->sc_link_sent = link;
		RGE_UNLOCK(sc);
		mac_link_update(sc->sc_mh, link);
		RGE_LOCK(sc);
	}
	sc->sc_link_notifying = B_FALSE;
}

/*
 * Make the MAC upcalls gathered under sc_mtx. Called with sc_mtx held and
 * returns with it released. sc_upcalls counts the threads in here so that
 * rtge_m_stop() can wait for them; MAC requires that no upcall is in progress
 * once mc_stop() returns.
 */
static void
rtge_deliver(struct rge_softc *sc, mblk_t *rxchain, boolean_t tx_update)
{
	RGE_ASSERT_LOCKED(sc);

	if (rxchain == NULL && !tx_update && sc->sc_link_sent == sc->sc_link) {
		RGE_UNLOCK(sc);
		return;
	}

	sc->sc_upcalls++;
	RGE_UNLOCK(sc);

	if (rxchain != NULL)
		mac_rx(sc->sc_mh, NULL, rxchain);
	if (tx_update)
		mac_tx_update(sc->sc_mh);

	RGE_LOCK(sc);
	rtge_link_notify(sc);
	if (--sc->sc_upcalls == 0)
		cv_broadcast(&sc->sc_upcall_cv);
	RGE_UNLOCK(sc);
}

static void
rtge_link_check(struct rge_softc *sc)
{
	link_duplex_t duplex = LINK_DUPLEX_UNKNOWN;
	mac_ether_media_t media = ETHER_MEDIA_NONE;
	uint64_t speed = 0;
	uint16_t status;

	RGE_ASSERT_LOCKED(sc);

	if (!rge_get_link_status(sc)) {
		rtge_link_set(sc, LINK_STATE_DOWN, 0, duplex, media);
		return;
	}

	status = RGE_READ_2(sc, RGE_PHYSTAT);
	if ((status & RGE_PHYSTAT_FDX) != 0 ||
	    (status & (RGE_PHYSTAT_1000MBPS | RGE_PHYSTAT_2500MBPS |
	    RGE_PHYSTAT_5000MBPS | RGE_PHYSTAT_10000MBPS)) != 0)
		duplex = LINK_DUPLEX_FULL;
	else
		duplex = LINK_DUPLEX_HALF;

	if ((status & RGE_PHYSTAT_10MBPS) != 0) {
		speed = 10;
		media = ETHER_MEDIA_10BASE_T;
	} else if ((status & RGE_PHYSTAT_100MBPS) != 0) {
		speed = 100;
		media = ETHER_MEDIA_100BASE_TX;
	} else if ((status & RGE_PHYSTAT_1000MBPS) != 0) {
		speed = 1000;
		media = ETHER_MEDIA_1000BASE_T;
	} else if ((status & RGE_PHYSTAT_2500MBPS) != 0) {
		speed = 2500;
		media = ETHER_MEDIA_2500BASE_T;
	} else if ((status & RGE_PHYSTAT_5000MBPS) != 0) {
		speed = 5000;
		media = ETHER_MEDIA_5000BASE_T;
	} else if ((status & RGE_PHYSTAT_10000MBPS) != 0) {
		speed = 10000;
		media = ETHER_MEDIA_10GBASE_T;
	}

	rtge_link_set(sc, LINK_STATE_UP, speed * 1000000, duplex, media);
}

static uint32_t
rtge_ether_crc32_be(const uint8_t *addr)
{
	uint32_t crc = 0xffffffff, carry;
	uint8_t data;
	uint_t i, bit;

	for (i = 0; i < ETHERADDRL; i++) {
		data = addr[i];
		for (bit = 0; bit < 8; bit++) {
			carry = ((crc & 0x80000000) ? 1 : 0) ^ (data & 0x01);
			crc <<= 1;
			data >>= 1;
			if (carry)
				crc = (crc ^ 0x04c11db6) | carry;
		}
	}

	return (crc);
}

/*
 * Program the RX filter and the multicast hash.
 */
static void
rtge_iff_locked(struct rge_softc *sc)
{
	uint32_t hashes[2];
	uint32_t rxfilt;
	uint_t i;

	RGE_ASSERT_LOCKED(sc);

	rxfilt = RGE_READ_4(sc, RGE_RXCFG);
	rxfilt &= ~(RGE_RXCFG_ALLPHYS | RGE_RXCFG_MULTI);
	rxfilt |= RGE_RXCFG_INDIV | RGE_RXCFG_BROAD | RGE_RXCFG_MULTI;

	if (sc->sc_promisc) {
		rxfilt |= RGE_RXCFG_ALLPHYS;
		hashes[0] = hashes[1] = 0xffffffff;
	} else {
		hashes[0] = hashes[1] = 0;
		for (i = 0; i < RTGE_MCAST_BUCKETS; i++) {
			if (sc->sc_mcast_ref[i] == 0)
				continue;
			if (i < 32)
				hashes[0] |= (1U << i);
			else
				hashes[1] |= (1U << (i - 32));
		}
	}

	RGE_WRITE_4(sc, RGE_RXCFG, rxfilt);
	RGE_WRITE_4(sc, RGE_MAR0, bswap32(hashes[1]));
	RGE_WRITE_4(sc, RGE_MAR4, bswap32(hashes[0]));
}

/*
 * Advertise every speed the chip supports and restart autonegotiation. This
 * is the IFM_AUTO case of FreeBSD's rge_ifmedia_upd().
 */
static void
rtge_media_auto(struct rge_softc *sc)
{
	uint16_t val;

	/* Disable Gigabit Lite. */
	RGE_PHY_CLRBIT(sc, 0xa428, 0x0200);
	RGE_PHY_CLRBIT(sc, 0xa5ea, 0x0001);
	if (RGE_TYPE_R26(sc) || sc->rge_type == MAC_R27)
		RGE_PHY_CLRBIT(sc, 0xa5ea, 0x0007);

	val = rge_read_phy_ocp(sc, 0xa5d4);
	val |= RGE_ADV_2500TFDX;
	if (RGE_TYPE_R26(sc))
		val |= RGE_ADV_5000TFDX;
	else if (sc->rge_type == MAC_R27)
		val |= RGE_ADV_5000TFDX | RGE_ADV_10000TFDX;

	/* FreeBSD leaves the selector field zero; write the 802.3 value. */
	rge_write_phy(sc, 0, MII_ANAR, ANAR_TX_FD | ANAR_TX | ANAR_10_FD |
	    ANAR_10 | ANAR_PAUSE_ASYM | ANAR_FC | ANAR_CSMA);
	rge_write_phy(sc, 0, MII_100T2CR,
	    GTCR_ADV_1000TFDX | GTCR_ADV_1000THDX);
	rge_write_phy_ocp(sc, 0xa5d4, val);
	rge_write_phy(sc, 0, MII_BMCR, BMCR_RESET | BMCR_AUTOEN |
	    BMCR_STARTNEG);
}

/*
 * Stop the chip. The descriptor rings are rebuilt by the next init.
 */
static void
rtge_stop_locked(struct rge_softc *sc)
{
	RGE_ASSERT_LOCKED(sc);

	sc->sc_running = B_FALSE;
	sc->sc_need_reset = B_FALSE;
	sc->sc_retry_wait = 0;
	sc->rge_timerintr = 0;
	sc->sc_watchdog = 0;

	RGE_CLRBIT_4(sc, RGE_RXCFG, RGE_RXCFG_ALLPHYS | RGE_RXCFG_INDIV |
	    RGE_RXCFG_MULTI | RGE_RXCFG_BROAD | RGE_RXCFG_RUNT |
	    RGE_RXCFG_ERRPKT);

	rge_hw_reset(sc);

	RGE_MAC_CLRBIT(sc, 0xc0ac, 0x1f80);

	sc->sc_tx_prod = sc->sc_tx_cons = 0;
}

/*
 * Bring the chip up. This follows FreeBSD's rge_init_locked() step for step;
 * the differences are noted where they occur.
 */
static int
rtge_init_locked(struct rge_softc *sc)
{
	uint32_t rxconf, val;
	int i, num_miti;

	RGE_ASSERT_LOCKED(sc);

	rtge_stop_locked(sc);

	/* Set MAC address. */
	rge_set_macaddr(sc, sc->sc_macaddr);

	/* Initialize RX and TX descriptors lists. */
	rtge_rx_list_init(sc);
	rtge_tx_list_init(sc);

	if (rge_chipinit(sc) != 0) {
		rtge_log(sc, CE_WARN, "chip initialization failed");
		return (EIO);
	}

	if (rge_phy_config(sc) != 0)
		return (EIO);

	RGE_SETBIT_1(sc, RGE_EECMD, RGE_EECMD_WRITECFG);

	RGE_CLRBIT_1(sc, 0xf1, 0x80);
	rge_disable_aspm_clkreq(sc);
	RGE_WRITE_2(sc, RGE_EEE_TXIDLE_TIMER,
	    RGE_JUMBO_MTU + ETHER_HDR_LEN + 32);

	/* Load the addresses of the RX and TX lists into the chip. */
	RGE_WRITE_4(sc, RGE_RXDESC_ADDR_LO, RGE_ADDR_LO(sc->sc_rx_ring.rd_pa));
	RGE_WRITE_4(sc, RGE_RXDESC_ADDR_HI, RGE_ADDR_HI(sc->sc_rx_ring.rd_pa));
	RGE_WRITE_4(sc, RGE_TXDESC_ADDR_LO, RGE_ADDR_LO(sc->sc_tx_ring.rd_pa));
	RGE_WRITE_4(sc, RGE_TXDESC_ADDR_HI, RGE_ADDR_HI(sc->sc_tx_ring.rd_pa));

	/* Set the initial RX and TX configurations. */
	if (sc->rge_type == MAC_R25)
		rxconf = RGE_RXCFG_CONFIG;
	else if (sc->rge_type == MAC_R25B)
		rxconf = RGE_RXCFG_CONFIG_8125B;
	else if (RGE_TYPE_R25D(sc))
		rxconf = RGE_RXCFG_CONFIG_8125D;
	else
		rxconf = RGE_RXCFG_CONFIG_8126;
	RGE_WRITE_4(sc, RGE_RXCFG, rxconf);
	RGE_WRITE_4(sc, RGE_TXCFG, RGE_TXCFG_CONFIG);

	val = rge_read_csi(sc, 0x70c) & ~0x3f000000;
	rge_write_csi(sc, 0x70c, val | 0x27000000);

	if (RGE_TYPE_R26(sc) || sc->rge_type == MAC_R27) {
		/* Disable L1 timeout. */
		val = rge_read_csi(sc, 0x890) & ~0x00000001;
		rge_write_csi(sc, 0x890, val);
	} else if (!RGE_TYPE_R25D(sc)) {
		RGE_WRITE_2(sc, 0x0382, 0x221b);
	}

	RGE_WRITE_1(sc, RGE_RSS_CTRL, 0);

	/* One RX queue. */
	val = RGE_READ_2(sc, RGE_RXQUEUE_CTRL) & ~0x001c;
	RGE_WRITE_2(sc, RGE_RXQUEUE_CTRL, val);

	RGE_CLRBIT_1(sc, RGE_CFG1, RGE_CFG1_SPEED_DOWN);

	rge_write_mac_ocp(sc, 0xc140, 0xffff);
	rge_write_mac_ocp(sc, 0xc142, 0xffff);

	RGE_MAC_SETBIT(sc, 0xeb58, 0x0001);

	if (RGE_TYPE_R26(sc) || sc->rge_type == MAC_R27) {
		RGE_CLRBIT_1(sc, 0xd8, 0x02);
		if (sc->rge_type == MAC_R27) {
			RGE_CLRBIT_1(sc, 0x20e4, 0x04);
			RGE_MAC_CLRBIT(sc, 0xe00c, 0x1000);
			RGE_MAC_CLRBIT(sc, 0xc0c2, 0x0040);
		}
	}

	val = rge_read_mac_ocp(sc, 0xe614);
	val &= (sc->rge_type == MAC_R27) ? ~0x0f00 : ~0x0700;
	if (sc->rge_type == MAC_R25 || RGE_TYPE_R25D(sc))
		rge_write_mac_ocp(sc, 0xe614, val | 0x0300);
	else if (sc->rge_type == MAC_R25B)
		rge_write_mac_ocp(sc, 0xe614, val | 0x0200);
	else if (RGE_TYPE_R26(sc))
		rge_write_mac_ocp(sc, 0xe614, val | 0x0300);
	else
		rge_write_mac_ocp(sc, 0xe614, val | 0x0f00);

	/* One queue. */
	val = rge_read_mac_ocp(sc, 0xe63e) & ~0x0c00;
	rge_write_mac_ocp(sc, 0xe63e, val);

	val = rge_read_mac_ocp(sc, 0xe63e) & ~0x0030;
	rge_write_mac_ocp(sc, 0xe63e, val | 0x0020);

	RGE_MAC_CLRBIT(sc, 0xc0b4, 0x0001);
	RGE_MAC_SETBIT(sc, 0xc0b4, 0x0001);

	RGE_MAC_SETBIT(sc, 0xc0b4, 0x000c);

	val = rge_read_mac_ocp(sc, 0xeb6a) & ~0x00ff;
	rge_write_mac_ocp(sc, 0xeb6a, val | 0x0033);

	val = rge_read_mac_ocp(sc, 0xeb50) & ~0x03e0;
	rge_write_mac_ocp(sc, 0xeb50, val | 0x0040);

	RGE_MAC_CLRBIT(sc, 0xe056, 0x00f0);

	RGE_WRITE_1(sc, RGE_TDFNR, 0x10);

	RGE_MAC_CLRBIT(sc, 0xe040, 0x1000);

	val = rge_read_mac_ocp(sc, 0xea1c) & ~0x0003;
	rge_write_mac_ocp(sc, 0xea1c, val | 0x0001);

	if (RGE_TYPE_R25D(sc))
		rge_write_mac_ocp(sc, 0xe0c0, 0x4403);
	else
		rge_write_mac_ocp(sc, 0xe0c0, 0x4000);

	RGE_MAC_SETBIT(sc, 0xe052, 0x0060);
	RGE_MAC_CLRBIT(sc, 0xe052, 0x0088);

	val = rge_read_mac_ocp(sc, 0xd430) & ~0x0fff;
	rge_write_mac_ocp(sc, 0xd430, val | 0x045f);

	RGE_SETBIT_1(sc, RGE_DLLPR, RGE_DLLPR_PFM_EN | RGE_DLLPR_TX_10M_PS_EN);

	if (sc->rge_type == MAC_R25)
		RGE_SETBIT_1(sc, RGE_MCUCMD, 0x01);

	if (!RGE_TYPE_R25D(sc)) {
		/* Disable EEE plus. */
		RGE_MAC_CLRBIT(sc, 0xe080, 0x0002);
	}

	if (RGE_TYPE_R26(sc) || sc->rge_type == MAC_R27)
		RGE_MAC_CLRBIT(sc, 0xea1c, 0x0304);
	else
		RGE_MAC_CLRBIT(sc, 0xea1c, 0x0004);

	/* Clear tcam entries. */
	RGE_MAC_SETBIT(sc, 0xeb54, 0x0001);
	DELAY(1);
	RGE_MAC_CLRBIT(sc, 0xeb54, 0x0001);

	RGE_CLRBIT_2(sc, 0x1880, 0x0030);

	/*
	 * FreeBSD writes this value back through rge_write_phy_ocp(). OpenBSD,
	 * which it was ported from, writes the MAC OCP register it was read
	 * from.
	 */
	if (sc->rge_type == MAC_R27) {
		val = rge_read_mac_ocp(sc, 0xd40c) & ~0xe038;
		rge_write_mac_ocp(sc, 0xd40c, val | 0x8020);
	}

	/*
	 * Config interrupt type. On the RTL8127 FreeBSD only clears
	 * RGE_INT_CFG0_AVOID_MISS_INTR. RGE_INT_CFG0_EN selects the per-vector
	 * interrupt registers, which this driver does not use, and with
	 * AUTO_CLEAR_IMR set the chip clears RGE_IMR by itself. Clear both
	 * as OpenBSD does when it runs with a single vector.
	 */
	if (sc->rge_type == MAC_R27) {
		RGE_CLRBIT_1(sc, RGE_INT_CFG0, RGE_INT_CFG0_EN |
		    RTGE_INT_CFG0_AUTO_CLEAR_IMR |
		    RGE_INT_CFG0_AVOID_MISS_INTR);
	} else if (sc->rge_type != MAC_R25) {
		RGE_CLRBIT_1(sc, RGE_INT_CFG0, RGE_INT_CFG0_EN);
	}

	/* Clear timer interrupts. */
	RGE_WRITE_4(sc, RGE_TIMERINT0, 0);
	RGE_WRITE_4(sc, RGE_TIMERINT1, 0);
	RGE_WRITE_4(sc, RGE_TIMERINT2, 0);
	RGE_WRITE_4(sc, RGE_TIMERINT3, 0);

	num_miti =
	    (sc->rge_type == MAC_R25B || RGE_TYPE_R26(sc)) ? 32 : 64;
	/* Clear interrupt moderation timer. */
	for (i = 0; i < num_miti; i++)
		RGE_WRITE_4(sc, RGE_INTMITI(i), 0);

	if (RGE_TYPE_R26(sc)) {
		RGE_CLRBIT_1(sc, RGE_INT_CFG0,
		    RGE_INT_CFG0_TIMEOUT_BYPASS | RGE_INT_CFG0_RDU_BYPASS_8126 |
		    RGE_INT_CFG0_MITIGATION_BYPASS);
		RGE_WRITE_2(sc, RGE_INT_CFG1, 0);
	}

	RGE_MAC_SETBIT(sc, 0xc0ac, 0x1f80);

	rge_write_mac_ocp(sc, 0xe098, 0xc302);

	RGE_MAC_CLRBIT(sc, 0xe032, 0x0003);
	val = rge_read_csi(sc, 0x98) & ~0x0000ff00;
	rge_write_csi(sc, 0x98, val);

	if (RGE_TYPE_R25D(sc)) {
		val = rge_read_mac_ocp(sc, 0xe092) & ~0x00ff;
		rge_write_mac_ocp(sc, 0xe092, val | 0x0008);
	} else {
		RGE_MAC_CLRBIT(sc, 0xe092, 0x00ff);
	}

	/* No VLAN tag stripping and no RX checksum offload. */
	RGE_CLRBIT_4(sc, RGE_RXCFG, RGE_RXCFG_VLANSTRIP);
	RGE_CLRBIT_2(sc, RGE_CPLUSCMD, RGE_CPLUSCMD_RXCSUM);
	(void) RGE_READ_2(sc, RGE_CPLUSCMD);

	/* Set Maximum frame size. */
	RGE_WRITE_2(sc, RGE_RXMAXSIZE, RGE_JUMBO_FRAMELEN);

	/* Disable RXDV gate. */
	RGE_CLRBIT_1(sc, RGE_PPSW, 0x08);
	DELAY(2000);

	/* Program promiscuous mode and multicast filters. */
	rtge_iff_locked(sc);

	/* As in FreeBSD, the 8-bit access truncates the mask to 0x01. */
	if (sc->rge_type == MAC_R27)
		RGE_CLRBIT_1(sc, RGE_RADMFIFO_PROTECT, 0x2001);

	rge_disable_aspm_clkreq(sc);

	RGE_CLRBIT_1(sc, RGE_EECMD, RGE_EECMD_WRITECFG);
	DELAY(10);

	rtge_media_auto(sc);

	/* Enable transmit and receive. */
	RGE_WRITE_1(sc, RGE_CMD, RGE_CMD_TXENB | RGE_CMD_RXENB);

	sc->sc_intr_seen = B_FALSE;
	sc->sc_intr_wait = 0;

	/* Enable interrupts. */
	rge_setup_intr(sc, RGE_IMTYPE_SIM);

	sc->sc_running = B_TRUE;

	return (0);
}

/*
 * Reset the chip after a TX timeout or a system error interrupt. Returns
 * B_TRUE if MAC was waiting for TX descriptors, all of which are free again.
 */
static boolean_t
rtge_restart_locked(struct rge_softc *sc)
{
	boolean_t blocked;

	RGE_ASSERT_LOCKED(sc);

	sc->sc_stats.rs_resets++;
	if (rtge_init_locked(sc) != 0) {
		rtge_log(sc, CE_WARN, "reset failed, retrying in %d seconds",
		    RTGE_RETRY_SECS);
		rtge_link_set(sc, LINK_STATE_DOWN, 0, LINK_DUPLEX_UNKNOWN,
		    ETHER_MEDIA_NONE);
	}

	blocked = sc->sc_tx_blocked;
	sc->sc_tx_blocked = B_FALSE;

	return (blocked);
}

static void
rtge_periodic(void *arg)
{
	struct rge_softc *sc = arg;
	mblk_t *rxchain = NULL, **rxtail = &rxchain;
	boolean_t tx_update = B_FALSE;

	RGE_LOCK(sc);

	if (sc->sc_running && !sc->sc_need_reset) {
		/*
		 * The moderation timer armed by rtge_init_locked() raises an
		 * interrupt shortly after start, with or without traffic. If
		 * none has arrived the interrupt path is broken, so say so
		 * once and poll the rings from here to keep the link usable.
		 */
		if (!sc->sc_intr_seen) {
			if (sc->sc_intr_wait < RTGE_INTR_WAIT_SECS &&
			    ++sc->sc_intr_wait == RTGE_INTR_WAIT_SECS) {
				rtge_log(sc, CE_WARN, "no %s interrupt "
				    "received, polling once a second",
				    rtge_intr_type_name(sc->sc_intr_type));
			}
			if (sc->sc_intr_wait == RTGE_INTR_WAIT_SECS) {
				(void) rtge_rxeof(sc, &rxtail);
				(void) rtge_txeof(sc, &tx_update);
			}
		}

		rtge_link_check(sc);

		/*
		 * The watchdog only runs while the link is up. Before giving
		 * up, reclaim once more: a lost interrupt is not a hung chip.
		 */
		if (sc->sc_link == LINK_STATE_UP && sc->sc_watchdog > 0 &&
		    --sc->sc_watchdog == 0) {
			(void) rtge_txeof(sc, &tx_update);
			if (sc->sc_watchdog == 0 &&
			    sc->sc_tx_cons != sc->sc_tx_prod) {
				rtge_log(sc, CE_WARN, "TX timeout (watchdog)");
				sc->sc_stats.rs_tx_timeouts++;
				sc->sc_need_reset = B_TRUE;
			}
		}
	} else if (sc->sc_started && !sc->sc_running) {
		/* An earlier reset failed; try again every so often. */
		if (++sc->sc_retry_wait >= RTGE_RETRY_SECS)
			sc->sc_need_reset = B_TRUE;
	}

	if (sc->sc_started && sc->sc_need_reset && rtge_restart_locked(sc))
		tx_update = B_TRUE;

	rtge_deliver(sc, rxchain, tx_update);
}

/*
 * The interrupt mask and moderation handling is FreeBSD's rge_intr_msi().
 * rge_intrs holds the sources enabled in the current moderation mode. In
 * RGE_IMTYPE_SIM mode RX and TX completions are masked and the chip timer
 * (RGE_ISR_PCS_TIMEOUT) polls the rings instead.
 */
static uint_t
rtge_intr(caddr_t arg1, caddr_t arg2 __unused)
{
	struct rge_softc *sc = (void *)arg1;
	mblk_t *rxchain = NULL, **rxtail = &rxchain;
	boolean_t tx_update = B_FALSE;
	uint32_t status;
	int rv;

	RGE_LOCK(sc);

	/* While a reset is pending RGE_IMR is zero and must stay that way. */
	if (!sc->sc_running || sc->sc_need_reset) {
		RGE_UNLOCK(sc);
		return (DDI_INTR_UNCLAIMED);
	}

	status = RGE_READ_4(sc, RGE_ISR);
	if (status == 0xffffffff || (status & sc->rge_intrs) == 0) {
		RGE_UNLOCK(sc);
		return (DDI_INTR_UNCLAIMED);
	}

	sc->sc_intr_seen = B_TRUE;

	/* Disable interrupts. */
	RGE_WRITE_4(sc, RGE_IMR, 0);

	RGE_WRITE_4(sc, RGE_ISR, status);

	rv = rtge_rxeof(sc, &rxtail);
	rv |= rtge_txeof(sc, &tx_update);

	if ((status & RGE_ISR_SYSTEM_ERR) != 0) {
		/*
		 * The chip must be reinitialized, which takes too long to do
		 * here. Interrupts stay masked until the periodic has done it.
		 */
		sc->sc_need_reset = B_TRUE;
		goto done;
	}

	if ((status & RGE_ISR_LINKCHG) != 0)
		rtge_link_check(sc);

	if (sc->rge_timerintr) {
		if (!rv) {
			/*
			 * Nothing needs to be processed, fallback
			 * to use TX/RX interrupts.
			 */
			rge_setup_intr(sc, RGE_IMTYPE_NONE);

			/*
			 * Recollect, mainly to avoid the possible
			 * race introduced by changing interrupt
			 * masks.
			 */
			(void) rtge_rxeof(sc, &rxtail);
			(void) rtge_txeof(sc, &tx_update);
		} else {
			RGE_WRITE_4(sc, RGE_TIMERCNT, 1);
		}
	} else if (rv) {
		/*
		 * Assume that using simulated interrupt moderation
		 * (hardware timer based) could reduce the interrupt
		 * rate.
		 */
		rge_setup_intr(sc, RGE_IMTYPE_SIM);
	}

	RGE_WRITE_4(sc, RGE_IMR, sc->rge_intrs);

done:
	rtge_deliver(sc, rxchain, tx_update);

	return (DDI_INTR_CLAIMED);
}

static int
rtge_m_start(void *arg)
{
	struct rge_softc *sc = arg;
	int ret;

	RGE_LOCK(sc);
	ret = rtge_init_locked(sc);
	sc->sc_started = (ret == 0);
	RGE_UNLOCK(sc);

	return (ret);
}

static void
rtge_m_stop(void *arg)
{
	struct rge_softc *sc = arg;
	boolean_t blocked;

	RGE_LOCK(sc);
	sc->sc_started = B_FALSE;
	rtge_stop_locked(sc);
	blocked = sc->sc_tx_blocked;
	sc->sc_tx_blocked = B_FALSE;
	rtge_link_set(sc, LINK_STATE_UNKNOWN, 0, LINK_DUPLEX_UNKNOWN,
	    ETHER_MEDIA_UNKNOWN);

	/* Nothing starts an upcall once the chip is stopped. */
	while (sc->sc_upcalls != 0)
		cv_wait(&sc->sc_upcall_cv, &sc->sc_mtx);
	rtge_link_notify(sc);
	RGE_UNLOCK(sc);

	if (blocked)
		mac_tx_update(sc->sc_mh);
}

static int
rtge_m_setpromisc(void *arg, boolean_t on)
{
	struct rge_softc *sc = arg;

	RGE_LOCK(sc);
	sc->sc_promisc = on;
	if (sc->sc_running)
		rtge_iff_locked(sc);
	RGE_UNLOCK(sc);

	return (0);
}

static int
rtge_m_multicst(void *arg, boolean_t add, const uint8_t *addr)
{
	struct rge_softc *sc = arg;
	uint_t bucket = rtge_ether_crc32_be(addr) >> 26;
	int ret = 0;

	RGE_LOCK(sc);
	if (add) {
		sc->sc_mcast_ref[bucket]++;
	} else if (sc->sc_mcast_ref[bucket] > 0) {
		sc->sc_mcast_ref[bucket]--;
	} else {
		ret = ENOENT;
	}
	if (ret == 0 && sc->sc_running)
		rtge_iff_locked(sc);
	RGE_UNLOCK(sc);

	return (ret);
}

static int
rtge_m_unicst(void *arg, const uint8_t *addr)
{
	struct rge_softc *sc = arg;

	RGE_LOCK(sc);
	bcopy(addr, sc->sc_macaddr, ETHERADDRL);
	if (sc->sc_running)
		rge_set_macaddr(sc, sc->sc_macaddr);
	RGE_UNLOCK(sc);

	return (0);
}

static int
rtge_m_getstat(void *arg, uint_t stat, uint64_t *val)
{
	struct rge_softc *sc = arg;
	struct rtge_stats *rs = &sc->sc_stats;
	int ret = 0;

	RGE_LOCK(sc);
	switch (stat) {
	case MAC_STAT_IFSPEED:
		*val = sc->sc_speed;
		break;
	case MAC_STAT_IPACKETS:
		*val = rs->rs_ipackets;
		break;
	case MAC_STAT_RBYTES:
		*val = rs->rs_rbytes;
		break;
	case MAC_STAT_MULTIRCV:
		*val = rs->rs_multircv;
		break;
	case MAC_STAT_BRDCSTRCV:
		*val = rs->rs_brdcstrcv;
		break;
	case MAC_STAT_IERRORS:
		*val = rs->rs_ierrors;
		break;
	case MAC_STAT_NORCVBUF:
		*val = rs->rs_norcvbuf;
		break;
	case MAC_STAT_OPACKETS:
		*val = rs->rs_opackets;
		break;
	case MAC_STAT_OBYTES:
		*val = rs->rs_obytes;
		break;
	case MAC_STAT_MULTIXMT:
		*val = rs->rs_multixmt;
		break;
	case MAC_STAT_BRDCSTXMT:
		*val = rs->rs_brdcstxmt;
		break;
	case MAC_STAT_OERRORS:
		*val = rs->rs_oerrors;
		break;
	case MAC_STAT_COLLISIONS:
		*val = rs->rs_collisions;
		break;
	case ETHER_STAT_TOOLONG_ERRORS:
		*val = rs->rs_toolong;
		break;
	case ETHER_STAT_LINK_DUPLEX:
		*val = sc->sc_duplex;
		break;
	case ETHER_STAT_LINK_AUTONEG:
	case ETHER_STAT_CAP_AUTONEG:
	case ETHER_STAT_ADV_CAP_AUTONEG:
		*val = 1;
		break;
	default:
		ret = ENOTSUP;
		break;
	}
	RGE_UNLOCK(sc);

	return (ret);
}

static int
rtge_m_getprop(void *arg, const char *name, mac_prop_id_t id, uint_t size,
    void *val)
{
	struct rge_softc *sc = arg;
	int ret = 0;

	RGE_LOCK(sc);
	switch (id) {
	case MAC_PROP_MTU:
		if (size < sizeof (uint32_t)) {
			ret = EOVERFLOW;
			break;
		}
		*(uint32_t *)val = ETHERMTU;
		break;
	case MAC_PROP_SPEED:
		if (size < sizeof (uint64_t)) {
			ret = EOVERFLOW;
			break;
		}
		bcopy(&sc->sc_speed, val, sizeof (uint64_t));
		break;
	case MAC_PROP_DUPLEX:
		if (size < sizeof (link_duplex_t)) {
			ret = EOVERFLOW;
			break;
		}
		bcopy(&sc->sc_duplex, val, sizeof (link_duplex_t));
		break;
	case MAC_PROP_STATUS:
		if (size < sizeof (link_state_t)) {
			ret = EOVERFLOW;
			break;
		}
		bcopy(&sc->sc_link, val, sizeof (link_state_t));
		break;
	case MAC_PROP_MEDIA:
		if (size < sizeof (mac_ether_media_t)) {
			ret = EOVERFLOW;
			break;
		}
		bcopy(&sc->sc_media, val, sizeof (mac_ether_media_t));
		break;
	case MAC_PROP_AUTONEG:
	case MAC_PROP_EN_AUTONEG:
		if (size < sizeof (uint8_t)) {
			ret = EOVERFLOW;
			break;
		}
		*(uint8_t *)val = 1;
		break;
	default:
		ret = ENOTSUP;
		break;
	}
	RGE_UNLOCK(sc);

	return (ret);
}

static void
rtge_m_propinfo(void *arg, const char *name, mac_prop_id_t id,
    mac_prop_info_handle_t prh)
{
	switch (id) {
	case MAC_PROP_MTU:
		mac_prop_info_set_perm(prh, MAC_PROP_PERM_READ);
		mac_prop_info_set_range_uint32(prh, ETHERMTU, ETHERMTU);
		break;
	case MAC_PROP_AUTONEG:
	case MAC_PROP_EN_AUTONEG:
		mac_prop_info_set_perm(prh, MAC_PROP_PERM_READ);
		mac_prop_info_set_default_uint8(prh, 1);
		break;
	case MAC_PROP_SPEED:
	case MAC_PROP_DUPLEX:
	case MAC_PROP_STATUS:
	case MAC_PROP_MEDIA:
		mac_prop_info_set_perm(prh, MAC_PROP_PERM_READ);
		break;
	default:
		break;
	}
}

static mac_callbacks_t rtge_m_callbacks = {
	.mc_callbacks = MC_GETPROP | MC_PROPINFO,
	.mc_getstat = rtge_m_getstat,
	.mc_start = rtge_m_start,
	.mc_stop = rtge_m_stop,
	.mc_setpromisc = rtge_m_setpromisc,
	.mc_multicst = rtge_m_multicst,
	.mc_unicst = rtge_m_unicst,
	.mc_tx = rtge_m_tx,
	.mc_getprop = rtge_m_getprop,
	.mc_propinfo = rtge_m_propinfo
};

static int
rtge_mac_register(struct rge_softc *sc)
{
	mac_register_t *mac;
	int ret;

	if ((mac = mac_alloc(MAC_VERSION)) == NULL)
		return (DDI_FAILURE);

	mac->m_type_ident = MAC_PLUGIN_IDENT_ETHER;
	mac->m_driver = sc;
	mac->m_dip = sc->sc_dip;
	mac->m_src_addr = sc->sc_macaddr;
	mac->m_callbacks = &rtge_m_callbacks;
	mac->m_min_sdu = 0;
	mac->m_max_sdu = ETHERMTU;
	mac->m_margin = VLAN_TAGSZ;

	ret = mac_register(mac, &sc->sc_mh);
	mac_free(mac);

	return (ret == 0 ? DDI_SUCCESS : DDI_FAILURE);
}

/*
 * FreeBSD maps the memory BAR at PCI_CONF_BASE2. Look that register up in
 * "reg" and fall back to the first memory BAR, as OpenBSD and Linux do.
 */
static int
rtge_find_bar(struct rge_softc *sc, uint_t *rnump)
{
	pci_regspec_t *regs;
	uint_t nelem, nregs, i, type;
	int found = -1;

	if (ddi_prop_lookup_int_array(DDI_DEV_T_ANY, sc->sc_dip,
	    DDI_PROP_DONTPASS, "reg", (int **)&regs, &nelem) !=
	    DDI_PROP_SUCCESS)
		return (DDI_FAILURE);

	/* Entry 0 is configuration space. */
	nregs = nelem * sizeof (int) / sizeof (pci_regspec_t);
	for (i = 1; i < nregs; i++) {
		type = regs[i].pci_phys_hi & PCI_ADDR_MASK;
		if (type != PCI_ADDR_MEM32 && type != PCI_ADDR_MEM64)
			continue;
		if (PCI_REG_REG_G(regs[i].pci_phys_hi) == PCI_CONF_BASE2) {
			found = i;
			break;
		}
		if (found == -1)
			found = i;
	}
	ddi_prop_free(regs);

	if (found == -1)
		return (DDI_FAILURE);

	*rnump = found;
	return (DDI_SUCCESS);
}

static int
rtge_map_regs(struct rge_softc *sc)
{
	uint_t rnum;
	off_t size;

	if (rtge_find_bar(sc, &rnum) != DDI_SUCCESS) {
		rtge_log(sc, CE_WARN, "no memory BAR found");
		return (DDI_FAILURE);
	}

	if (ddi_dev_regsize(sc->sc_dip, rnum, &size) != DDI_SUCCESS ||
	    size < RTGE_REG_MINSIZE) {
		rtge_log(sc, CE_WARN, "register BAR (reg %u) is too small",
		    rnum);
		return (DDI_FAILURE);
	}

	if (ddi_regs_map_setup(sc->sc_dip, rnum, &sc->rge_bhandle, 0, size,
	    &rtge_reg_acc_attr, &sc->rge_btag) != DDI_SUCCESS) {
		rtge_log(sc, CE_WARN, "failed to map registers (reg %u)",
		    rnum);
		return (DDI_FAILURE);
	}

	return (DDI_SUCCESS);
}

static int
rtge_intr_alloc(struct rge_softc *sc)
{
	static const int order[] = {
		DDI_INTR_TYPE_MSIX, DDI_INTR_TYPE_MSI, DDI_INTR_TYPE_FIXED
	};
	int types, actual;
	uint_t i;

	if (ddi_intr_get_supported_types(sc->sc_dip, &types) != DDI_SUCCESS) {
		rtge_log(sc, CE_WARN, "failed to get supported interrupt "
		    "types");
		return (DDI_FAILURE);
	}
	types &= rtge_intr_types;

	for (i = 0; i < nitems(order); i++) {
		if ((types & order[i]) == 0)
			continue;

		actual = 0;
		if (ddi_intr_alloc(sc->sc_dip, &sc->sc_intrh, order[i], 0, 1,
		    &actual, DDI_INTR_ALLOC_STRICT) != DDI_SUCCESS ||
		    actual != 1)
			continue;

		if (ddi_intr_get_pri(sc->sc_intrh, &sc->sc_intr_pri) !=
		    DDI_SUCCESS ||
		    sc->sc_intr_pri >= ddi_intr_get_hilevel_pri() ||
		    ddi_intr_get_cap(sc->sc_intrh, &sc->sc_intr_cap) !=
		    DDI_SUCCESS) {
			(void) ddi_intr_free(sc->sc_intrh);
			continue;
		}

		sc->sc_intr_type = order[i];
		return (DDI_SUCCESS);
	}

	rtge_log(sc, CE_WARN, "failed to allocate an interrupt "
	    "(supported types 0x%x)", types);
	return (DDI_FAILURE);
}

static int
rtge_intr_enable(struct rge_softc *sc)
{
	if ((sc->sc_intr_cap & DDI_INTR_FLAG_BLOCK) != 0)
		return (ddi_intr_block_enable(&sc->sc_intrh, 1));
	return (ddi_intr_enable(sc->sc_intrh));
}

static void
rtge_intr_disable(struct rge_softc *sc)
{
	if ((sc->sc_intr_cap & DDI_INTR_FLAG_BLOCK) != 0)
		(void) ddi_intr_block_disable(&sc->sc_intrh, 1);
	else
		(void) ddi_intr_disable(sc->sc_intrh);
}

static void
rtge_teardown(struct rge_softc *sc)
{
	if ((sc->sc_attach & RTGE_ATTACH_PERIODIC) != 0)
		ddi_periodic_delete(sc->sc_periodic);

	if ((sc->sc_attach & RTGE_ATTACH_MUTEX) != 0) {
		RGE_LOCK(sc);
		rtge_stop_locked(sc);
		RGE_UNLOCK(sc);
	}

	if ((sc->sc_attach & RTGE_ATTACH_INTR_EN) != 0)
		rtge_intr_disable(sc);
	if ((sc->sc_attach & RTGE_ATTACH_INTR_HDLR) != 0)
		(void) ddi_intr_remove_handler(sc->sc_intrh);

	/*
	 * rge_hw_reset() does not report whether the chip stopped. With bus
	 * mastering off it cannot touch the DMA memory freed below.
	 */
	if ((sc->sc_attach & RTGE_ATTACH_CFG) != 0) {
		pci_config_put16(sc->sc_cfgh, PCI_CONF_COMM,
		    pci_config_get16(sc->sc_cfgh, PCI_CONF_COMM) &
		    ~PCI_COMM_ME);
	}

	if ((sc->sc_attach & RTGE_ATTACH_DMA) != 0)
		rtge_freemem(sc);
	if ((sc->sc_attach & RTGE_ATTACH_MUTEX) != 0) {
		cv_destroy(&sc->sc_upcall_cv);
		mutex_destroy(&sc->sc_mtx);
	}
	if ((sc->sc_attach & RTGE_ATTACH_INTR_ALLOC) != 0)
		(void) ddi_intr_free(sc->sc_intrh);
	if ((sc->sc_attach & RTGE_ATTACH_REGS) != 0)
		ddi_regs_map_free(&sc->rge_btag);
	if ((sc->sc_attach & RTGE_ATTACH_CFG) != 0)
		pci_config_teardown(&sc->sc_cfgh);

	ddi_set_driver_private(sc->sc_dip, NULL);
	kmem_free(sc, sizeof (*sc));
}

static boolean_t
rtge_addr_valid(const uint8_t *ea)
{
	return ((ea[0] & 0x01) == 0 &&
	    (ea[0] | ea[1] | ea[2] | ea[3] | ea[4] | ea[5]) != 0);
}

static int
rtge_attach(dev_info_t *dip, ddi_attach_cmd_t cmd)
{
	struct rge_softc *sc;
	const struct rtge_chip *chip = NULL;
	uint8_t idaddr[ETHERADDRL];
	uint8_t *ea;
	uint_t i;
	int ret;

	if (cmd != DDI_ATTACH)
		return (DDI_FAILURE);

	sc = kmem_zalloc(sizeof (*sc), KM_SLEEP);
	sc->sc_dip = dip;
	sc->sc_link = LINK_STATE_UNKNOWN;
	sc->sc_link_sent = LINK_STATE_UNKNOWN;
	sc->sc_duplex = LINK_DUPLEX_UNKNOWN;
	sc->sc_media = ETHER_MEDIA_UNKNOWN;
	ddi_set_driver_private(dip, sc);

	if (pci_config_setup(dip, &sc->sc_cfgh) != DDI_SUCCESS) {
		rtge_log(sc, CE_WARN, "failed to map PCI configuration space");
		goto fail;
	}
	sc->sc_attach |= RTGE_ATTACH_CFG;

	/* Enable bus mastering */
	pci_config_put16(sc->sc_cfgh, PCI_CONF_COMM,
	    pci_config_get16(sc->sc_cfgh, PCI_CONF_COMM) | PCI_COMM_MAE |
	    PCI_COMM_ME);

	if (rtge_map_regs(sc) != DDI_SUCCESS)
		goto fail;
	sc->sc_attach |= RTGE_ATTACH_REGS;

	/* Determine hardware revision */
	sc->sc_hwrev = RGE_READ_4(sc, RGE_TXCFG) & RGE_TXCFG_HWREV;
	for (i = 0; i < nitems(rtge_chips); i++) {
		if (rtge_chips[i].rc_hwrev == sc->sc_hwrev) {
			chip = &rtge_chips[i];
			break;
		}
	}
	if (chip == NULL) {
		rtge_log(sc, CE_WARN, "unknown version 0x%08x", sc->sc_hwrev);
		goto fail;
	}
	sc->rge_type = chip->rc_type;

	if (rtge_intr_alloc(sc) != DDI_SUCCESS)
		goto fail;
	sc->sc_attach |= RTGE_ATTACH_INTR_ALLOC;

	mutex_init(&sc->sc_mtx, NULL, MUTEX_DRIVER,
	    DDI_INTR_PRI(sc->sc_intr_pri));
	cv_init(&sc->sc_upcall_cv, NULL, CV_DRIVER, NULL);
	sc->sc_attach |= RTGE_ATTACH_MUTEX;

	rge_config_imtype(sc, RGE_IMTYPE_SIM);

	RGE_LOCK(sc);
	if (rge_chipinit(sc) != 0) {
		RGE_UNLOCK(sc);
		rtge_log(sc, CE_WARN, "chip initialization failed");
		goto fail;
	}
	/*
	 * rge_get_macaddr() returns the backup address registers and copies
	 * them over the ID registers. Save the ID registers first; like
	 * Linux, use them if the backup address is not valid.
	 */
	for (i = 0; i < ETHERADDRL; i++)
		idaddr[i] = RGE_READ_1(sc, RGE_MAC0 + i);
	rge_get_macaddr(sc, sc->sc_macaddr);
	RGE_UNLOCK(sc);

	ea = sc->sc_macaddr;
	if (!rtge_addr_valid(ea) && rtge_addr_valid(idaddr))
		bcopy(idaddr, ea, ETHERADDRL);
	if (!rtge_addr_valid(ea)) {
		rtge_log(sc, CE_WARN, "no MAC address found, using a random "
		    "one");
		(void) random_get_pseudo_bytes(ea, ETHERADDRL);
		ea[0] &= ~0x01;
		ea[0] |= 0x02;
	}

	if (rtge_allocmem(sc) != DDI_SUCCESS)
		goto fail;
	sc->sc_attach |= RTGE_ATTACH_DMA;

	if (ddi_intr_add_handler(sc->sc_intrh, rtge_intr, sc, NULL) !=
	    DDI_SUCCESS) {
		rtge_log(sc, CE_WARN, "failed to add the interrupt handler");
		goto fail;
	}
	sc->sc_attach |= RTGE_ATTACH_INTR_HDLR;

	if ((ret = rtge_intr_enable(sc)) != DDI_SUCCESS) {
		rtge_log(sc, CE_WARN, "failed to enable the interrupt: %d",
		    ret);
		goto fail;
	}
	sc->sc_attach |= RTGE_ATTACH_INTR_EN;

	sc->sc_periodic = ddi_periodic_add(rtge_periodic, sc, NANOSEC,
	    DDI_IPL_0);
	sc->sc_attach |= RTGE_ATTACH_PERIODIC;

	/*
	 * Registering last leaves nothing to unwind once MAC can call in.
	 * Until m_start the interrupt handler and the periodic do nothing.
	 */
	if (rtge_mac_register(sc) != DDI_SUCCESS) {
		rtge_log(sc, CE_WARN, "failed to register with MAC");
		goto fail;
	}

	cmn_err(CE_CONT, "%s%d: %s (0x%08x) address "
	    "%02x:%02x:%02x:%02x:%02x:%02x, %s interrupt\n",
	    ddi_driver_name(dip), ddi_get_instance(dip), chip->rc_name,
	    sc->sc_hwrev, ea[0], ea[1], ea[2], ea[3], ea[4], ea[5],
	    rtge_intr_type_name(sc->sc_intr_type));

	return (DDI_SUCCESS);

fail:
	rtge_teardown(sc);
	return (DDI_FAILURE);
}

static int
rtge_detach(dev_info_t *dip, ddi_detach_cmd_t cmd)
{
	struct rge_softc *sc = ddi_get_driver_private(dip);

	if (cmd != DDI_DETACH || sc == NULL)
		return (DDI_FAILURE);

	if (mac_unregister(sc->sc_mh) != 0)
		return (DDI_FAILURE);

	rtge_teardown(sc);

	return (DDI_SUCCESS);
}

/*
 * Runs single threaded with interrupts off, so this takes no lock and calls
 * only the parts of the hardware layer that do not assert one.
 */
static int
rtge_quiesce(dev_info_t *dip)
{
	struct rge_softc *sc = ddi_get_driver_private(dip);

	if (sc == NULL)
		return (DDI_FAILURE);

	sc->sc_quiesced = B_TRUE;

	RGE_CLRBIT_4(sc, RGE_RXCFG, RGE_RXCFG_ALLPHYS | RGE_RXCFG_INDIV |
	    RGE_RXCFG_MULTI | RGE_RXCFG_BROAD | RGE_RXCFG_RUNT |
	    RGE_RXCFG_ERRPKT);
	rge_hw_reset(sc);
	RGE_MAC_CLRBIT(sc, 0xc0ac, 0x1f80);

	/* rge_hw_reset() does not say whether the reset completed. */
	if ((RGE_READ_1(sc, RGE_CMD) & RGE_CMD_RESET) != 0)
		return (DDI_FAILURE);

	return (DDI_SUCCESS);
}

DDI_DEFINE_STREAM_OPS(rtge_dev_ops, nulldev, nulldev, rtge_attach,
    rtge_detach, nodev, NULL, D_MP, NULL, rtge_quiesce);

static struct modldrv rtge_modldrv = {
	.drv_modops = &mod_driverops,
	.drv_linkinfo = "Realtek RTL8125/8126/8127 Ethernet",
	.drv_dev_ops = &rtge_dev_ops
};

static struct modlinkage rtge_modlinkage = {
	.ml_rev = MODREV_1,
	.ml_linkage = { &rtge_modldrv, NULL }
};

int
_init(void)
{
	int ret;

	mac_init_ops(&rtge_dev_ops, "rtge");
	if ((ret = mod_install(&rtge_modlinkage)) != 0)
		mac_fini_ops(&rtge_dev_ops);

	return (ret);
}

int
_info(struct modinfo *modinfop)
{
	return (mod_info(&rtge_modlinkage, modinfop));
}

int
_fini(void)
{
	int ret;

	if ((ret = mod_remove(&rtge_modlinkage)) == 0)
		mac_fini_ops(&rtge_dev_ops);

	return (ret);
}
