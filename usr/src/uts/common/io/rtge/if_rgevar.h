/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2019, 2020, 2025 Kevin Lo <kevlo@openbsd.org>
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

/*	$OpenBSD: if_rgereg.h,v 1.15 2025/09/19 00:41:14 kevlo Exp $	*/

#ifndef	__IF_RGEVAR_H__
#define	__IF_RGEVAR_H__

#define	RGE_LOCK(sc)		(mutex_enter(&(sc)->sc_mtx))
#define	RGE_UNLOCK(sc)		(mutex_exit(&(sc)->sc_mtx))
#define	RGE_ASSERT_LOCKED(sc)	ASSERT(mutex_owned(&(sc)->sc_mtx))
#define	RGE_ASSERT_UNLOCKED(sc)	ASSERT(!mutex_owned(&(sc)->sc_mtx))

enum rge_mac_type {
	MAC_UNKNOWN = 1,
	MAC_R25,
	MAC_R25B,
	MAC_R25D_1,
	MAC_R25D_2,
	MAC_R26_1,
	MAC_R26_2,
	MAC_R27
};

struct rtge_dma {
	ddi_dma_handle_t	rd_dmah;
	ddi_acc_handle_t	rd_acch;
	caddr_t			rd_va;
	uint64_t		rd_pa;
	boolean_t		rd_bound;
};

struct rtge_stats {
	uint64_t		rs_ipackets;
	uint64_t		rs_rbytes;
	uint64_t		rs_multircv;
	uint64_t		rs_brdcstrcv;
	uint64_t		rs_ierrors;
	uint64_t		rs_norcvbuf;
	uint64_t		rs_toolong;
	uint64_t		rs_opackets;
	uint64_t		rs_obytes;
	uint64_t		rs_multixmt;
	uint64_t		rs_brdcstxmt;
	uint64_t		rs_oerrors;
	uint64_t		rs_collisions;
	uint64_t		rs_tx_timeouts;
	uint64_t		rs_resets;
};

#define	RTGE_MCAST_BUCKETS	64

struct rge_softc {
	dev_info_t		*sc_dip;
	mac_handle_t		sc_mh;
	kmutex_t		sc_mtx;
	kcondvar_t		sc_upcall_cv;
	uint_t			sc_upcalls;
	uint_t			sc_attach;

	ddi_acc_handle_t	sc_cfgh;
	ddi_acc_handle_t	rge_btag;	/* register access handle */
	caddr_t			rge_bhandle;	/* mapped register base */

	ddi_intr_handle_t	sc_intrh;
	int			sc_intr_type;
	int			sc_intr_cap;
	uint_t			sc_intr_pri;
	ddi_periodic_t		sc_periodic;

	enum rge_mac_type	rge_type;
	uint32_t		sc_hwrev;
	uint64_t		rge_mcodever;
	uint16_t		rge_rcodever;

	uint32_t		rge_intrs;
	int			rge_timerintr;
#define	RGE_IMTYPE_NONE		0
#define	RGE_IMTYPE_SIM		1
	int			sc_watchdog;

	boolean_t		sc_started;
	boolean_t		sc_running;
	boolean_t		sc_need_reset;
	uint_t			sc_retry_wait;
	boolean_t		sc_quiesced;
	boolean_t		sc_promisc;
	boolean_t		sc_tx_blocked;
	boolean_t		sc_intr_seen;
	uint_t			sc_intr_wait;

	/* rge_get_macaddr() stores into this through uint32_t pointers. */
	uint8_t			sc_macaddr[8] __aligned(4);
	uint_t			sc_mcast_ref[RTGE_MCAST_BUCKETS];

	link_state_t		sc_link;
	link_state_t		sc_link_sent;
	boolean_t		sc_link_notifying;
	link_duplex_t		sc_duplex;
	uint64_t		sc_speed;
	mac_ether_media_t	sc_media;

	struct rtge_dma		sc_tx_ring;
	struct rge_tx_desc	*sc_tx_list;
	struct rtge_dma		sc_tx_buf[RGE_TX_LIST_CNT];
	uint16_t		sc_tx_len[RGE_TX_LIST_CNT];
	uint_t			sc_tx_prod;
	uint_t			sc_tx_cons;

	struct rtge_dma		sc_rx_ring;
	struct rge_rx_desc	*sc_rx_list;
	struct rtge_dma		sc_rx_buf[RGE_RX_LIST_CNT];
	uint_t			sc_rx_next;

	struct rtge_stats	sc_stats;
};

/*
 * Register space access macros.
 */
#define RGE_WRITE_4(sc, reg, val)	\
	bus_space_write_4(sc->rge_btag, sc->rge_bhandle, reg, val)
#define RGE_WRITE_2(sc, reg, val)	\
	bus_space_write_2(sc->rge_btag, sc->rge_bhandle, reg, val)
#define RGE_WRITE_1(sc, reg, val)	\
	bus_space_write_1(sc->rge_btag, sc->rge_bhandle, reg, val)

#define	RGE_WRITE_BARRIER_4(sc, reg)					\
	bus_space_barrier(sc->rge_btag, sc->rge_bhandle, reg, 4,	\
	    BUS_SPACE_BARRIER_WRITE)
#define	RGE_READ_BARRIER_4(sc, reg)					\
	bus_space_barrier(sc->rge_btag, sc->rge_bhandle, reg, 4,	\
	    BUS_SPACE_BARRIER_READ)


#define RGE_READ_4(sc, reg)		\
	bus_space_read_4(sc->rge_btag, sc->rge_bhandle, reg)
#define RGE_READ_2(sc, reg)		\
	bus_space_read_2(sc->rge_btag, sc->rge_bhandle, reg)
#define RGE_READ_1(sc, reg)		\
	bus_space_read_1(sc->rge_btag, sc->rge_bhandle, reg)

#define RGE_SETBIT_4(sc, reg, val)	\
	RGE_WRITE_4(sc, reg, RGE_READ_4(sc, reg) | (val))
#define RGE_SETBIT_2(sc, reg, val)	\
	RGE_WRITE_2(sc, reg, RGE_READ_2(sc, reg) | (val))
#define RGE_SETBIT_1(sc, reg, val)	\
	RGE_WRITE_1(sc, reg, RGE_READ_1(sc, reg) | (val))

#define RGE_CLRBIT_4(sc, reg, val)	\
	RGE_WRITE_4(sc, reg, RGE_READ_4(sc, reg) & ~(val))
#define RGE_CLRBIT_2(sc, reg, val)	\
	RGE_WRITE_2(sc, reg, RGE_READ_2(sc, reg) & ~(val))
#define RGE_CLRBIT_1(sc, reg, val)	\
	RGE_WRITE_1(sc, reg, RGE_READ_1(sc, reg) & ~(val))

#define RGE_EPHY_SETBIT(sc, reg, val)	\
	rge_write_ephy(sc, reg, rge_read_ephy(sc, reg) | (val))

#define RGE_EPHY_CLRBIT(sc, reg, val)	\
	rge_write_ephy(sc, reg, rge_read_ephy(sc, reg) & ~(val))

#define RGE_PHY_SETBIT(sc, reg, val)	\
	rge_write_phy_ocp(sc, reg, rge_read_phy_ocp(sc, reg) | (val))

#define RGE_PHY_CLRBIT(sc, reg, val)	\
	rge_write_phy_ocp(sc, reg, rge_read_phy_ocp(sc, reg) & ~(val))

#define RGE_MAC_SETBIT(sc, reg, val)	\
	rge_write_mac_ocp(sc, reg, rge_read_mac_ocp(sc, reg) | (val))

#define RGE_MAC_CLRBIT(sc, reg, val)	\
	rge_write_mac_ocp(sc, reg, rge_read_mac_ocp(sc, reg) & ~(val))

#endif	/* __IF_RGEVAR_H__ */
