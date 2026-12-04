/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright 2026 Edgecast Cloud LLC.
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

#ifndef	_RTGE_COMPAT_H
#define	_RTGE_COMPAT_H

/*
 * Maps the FreeBSD kernel interfaces used by the shared rge hardware layer
 * (if_rge_hw.c and its headers) onto their illumos equivalents.
 */

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/debug.h>
#include <sys/ccompile.h>
#include <sys/byteorder.h>
#include <sys/cmn_err.h>
#include <sys/mutex.h>
#include <sys/ethernet.h>
#include <sys/vlan.h>
#include <sys/mac_provider.h>
#include <sys/mac_ether.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>

#ifdef __cplusplus
extern "C" {
#endif

struct rge_softc;

#ifndef	nitems
#define	nitems(a)		(sizeof (a) / sizeof ((a)[0]))
#endif

#define	ETHER_ADDR_LEN		ETHERADDRL
#define	ETHER_HDR_LEN		(sizeof (struct ether_header))
#define	ETHER_CRC_LEN		ETHERFCSL
#define	ETHER_VLAN_ENCAP_LEN	VLAN_TAGSZ

#define	htole32(x)		LE_32(x)
#define	htole64(x)		LE_64(x)
#define	le32toh(x)		LE_32(x)
#define	bswap32(x)		BSWAP_32(x)

/*
 * The softc keeps the access handle in rge_btag and the mapped base of the
 * register BAR in rge_bhandle, so the RGE_READ and RGE_WRITE macros in
 * if_rgevar.h work unchanged.
 */
#define	RTGE_REGP(h, o, type)	((type *)(void *)((h) + (o)))

#define	bus_space_read_1(t, h, o)	ddi_get8((t), RTGE_REGP(h, o, uint8_t))
#define	bus_space_read_2(t, h, o)	\
	ddi_get16((t), RTGE_REGP(h, o, uint16_t))
#define	bus_space_read_4(t, h, o)	\
	ddi_get32((t), RTGE_REGP(h, o, uint32_t))
#define	bus_space_write_1(t, h, o, v)	\
	ddi_put8((t), RTGE_REGP(h, o, uint8_t), (v))
#define	bus_space_write_2(t, h, o, v)	\
	ddi_put16((t), RTGE_REGP(h, o, uint16_t), (v))
#define	bus_space_write_4(t, h, o, v)	\
	ddi_put32((t), RTGE_REGP(h, o, uint32_t), (v))

extern void rtge_log(struct rge_softc *, int, const char *, ...)
    __KPRINTFLIKE(3);

#define	RGE_PRINT_ERROR(sc, ...)	rtge_log((sc), CE_WARN, __VA_ARGS__)
#define	RGE_PRINT_WARN(sc, ...)		rtge_log((sc), CE_WARN, __VA_ARGS__)
#define	RGE_PRINT_INFO(sc, ...)		rtge_log((sc), CE_NOTE, __VA_ARGS__)

/* MII register numbers and bits, named as in FreeBSD's <dev/mii/mii.h>. */
#define	MII_BMCR		0x00
#define	BMCR_RESET		0x8000
#define	BMCR_AUTOEN		0x1000
#define	BMCR_PDOWN		0x0800
#define	BMCR_STARTNEG		0x0200

#define	MII_ANAR		0x04
#define	ANAR_PAUSE_ASYM		0x0800
#define	ANAR_FC			0x0400
#define	ANAR_TX_FD		0x0100
#define	ANAR_TX			0x0080
#define	ANAR_10_FD		0x0040
#define	ANAR_10			0x0020
#define	ANAR_CSMA		0x0001

#define	MII_100T2CR		0x09
#define	GTCR_ADV_1000TFDX	0x0200
#define	GTCR_ADV_1000THDX	0x0100

#ifdef __cplusplus
}
#endif

#endif	/* _RTGE_COMPAT_H */
