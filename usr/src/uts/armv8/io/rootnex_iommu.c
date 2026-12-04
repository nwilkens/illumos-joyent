/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 *
 * A full copy of the text of the CDDL should have accompanied this
 * source.  A copy of the CDDL is also available via the Internet at
 * http://www.illumos.org/license/CDDL.
 */

/*
 * Copyright 2026 Edgecast Cloud LLC.
 */

/*
 * DMA handles of devices behind an IOMMU.
 *
 * The IOMMU driver is asked about a device when a handle is allocated for
 * it, or at the handle's first bind if no IOMMU driver was loaded then.
 * It says that the device is translated, that it is not, or that it must
 * not do DMA, in which case the handle cannot be allocated or bound.  The
 * answer is kept for the life of the handle.
 *
 * The buffer of a translated bind is mapped at one run of I/O addresses,
 * all of it at once, which is then cut into the cookies and windows that
 * the DMA attributes call for.  dp_cookies keeps the physical addresses,
 * which cache maintenance in the sync path needs.  If the IOMMU driver
 * cannot undo a mapping the handle stays bound and cannot be freed, since
 * the device may still reach the buffer.
 */

#include <sys/types.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>
#include <sys/ddi_impldefs.h>
#include <sys/disp.h>
#include <sys/kmem.h>
#include <sys/rootnex.h>
#include <sys/sysmacros.h>

/* Bound on the cookies of one bind. */
#define	ROOTNEX_IOMMU_MAXCOOKIES	(1U << 21)

typedef struct rootnex_iommu_lim {
	uint64_t	ril_seg;
	uint64_t	ril_maxcookie;
	uint64_t	ril_maxxfer;
	uint64_t	ril_granular;
	uint_t		ril_sgllen;
} rootnex_iommu_lim_t;

const rootnex_iommu_ops_t *rootnex_iommu_ops;

/*
 * Cut the start of [addr, addr + max) into the cookies of one window and
 * return its size.  A cookie is no longer than ril_maxcookie and does not
 * cross a multiple of ril_seg + 1.
 */
static uint64_t
rootnex_iommu_window(uint64_t addr, uint64_t max,
    const rootnex_iommu_lim_t *lim, ddi_dma_cookie_t *cookies, uint_t *np)
{
	uint64_t size = 0;
	uint_t n = 0;

	while (size < max && n < lim->ril_sgllen) {
		uint64_t len = MIN(max - size, lim->ril_maxcookie);

		if (lim->ril_seg != UINT64_MAX) {
			len = MIN(len, lim->ril_seg -
			    ((addr + size) & lim->ril_seg) + 1);
		}
		if (cookies != NULL) {
			cookies[n].dmac_laddress = addr + size;
			cookies[n].dmac_size = len;
			cookies[n].dmac_type = 0;
		}
		size += len;
		n++;
	}

	*np = n;
	return (size);
}

/*
 * Cut size bytes at iova into windows of at most ril_sgllen cookies and
 * ril_maxxfer bytes.  Every window but the last is a whole number of
 * ril_granular bytes.  The cookies and windows are stored if there is
 * somewhere to store them, and counted either way.
 */
static int
rootnex_iommu_cut(uint64_t iova, uint64_t size,
    const rootnex_iommu_lim_t *lim, ddi_dma_cookie_t *cookies,
    rootnex_iommu_win_t *wins, uint_t *ncookiesp, uint_t *nwinp)
{
	uint64_t off = 0;
	uint_t ncookies = 0, nwin = 0;

	while (off < size) {
		uint64_t max = MIN(size - off, lim->ril_maxxfer);
		uint64_t wsize;
		uint_t n;

		wsize = rootnex_iommu_window(iova + off, max, lim, NULL, &n);
		if (off + wsize != size && wsize % lim->ril_granular != 0) {
			max = wsize - wsize % lim->ril_granular;
			wsize = rootnex_iommu_window(iova + off, max, lim,
			    NULL, &n);
		}
		if (wsize == 0 || n > ROOTNEX_IOMMU_MAXCOOKIES - ncookies)
			return (DDI_DMA_TOOBIG);

		if (cookies != NULL) {
			(void) rootnex_iommu_window(iova + off, max, lim,
			    cookies + ncookies, &n);
		}
		if (wins != NULL) {
			wins[nwin].riw_first = ncookies;
			wins[nwin].riw_count = n;
			wins[nwin].riw_off = off;
			wins[nwin].riw_size = wsize;
		}

		ncookies += n;
		nwin++;
		off += wsize;
	}

	*ncookiesp = ncookies;
	*nwinp = nwin;
	return (DDI_DMA_MAPPED);
}

/*
 * Find out, once, whether the DMA of the device a handle belongs to is
 * translated.  For a translated device the address attributes describe
 * the I/O address, which the IOMMU driver chooses: physical memory
 * anywhere will do, so nothing is ever bounced for its address.
 */
int
rootnex_iommu_resolve(rootnex_dma_t *dma, const ddi_dma_attr_t *attr)
{
	const rootnex_iommu_ops_t *ops = rootnex_iommu_ops;
	void *ctx;

	if (dma->dp_iommu_resolved || ops == NULL)
		return (DDI_SUCCESS);

	if (ops->rio_probe(dma->dp_dip, &ctx) != 0)
		return (DDI_FAILURE);

	if (ctx != NULL) {
		if (attr->dma_attr_seg != UINT64_MAX &&
		    !ISP2(attr->dma_attr_seg + 1)) {
			return (DDI_FAILURE);
		}
		dma->dp_sglinfo.si_flags &= ~_DDI_DMA_BOUNCE_ON_SEG;
		dma->dp_sglinfo.si_min_addr = 0;
		dma->dp_sglinfo.si_max_addr = UINT64_MAX;
	}

	dma->dp_iommu = ctx;
	dma->dp_iommu_resolved = B_TRUE;
	return (DDI_SUCCESS);
}

static void
rootnex_iommu_free(rootnex_dma_t *dma)
{
	if (dma->dp_iommu_cookies != &dma->dp_iommu_cookie &&
	    dma->dp_iommu_cookies != NULL) {
		kmem_free(dma->dp_iommu_cookies,
		    dma->dp_iommu_ncookies * sizeof (ddi_dma_cookie_t));
	}
	if (dma->dp_iommu_win != NULL) {
		kmem_free(dma->dp_iommu_win,
		    dma->dp_iommu_nwin * sizeof (rootnex_iommu_win_t));
	}
	dma->dp_iommu_cookies = NULL;
	dma->dp_iommu_ncookies = 0;
	dma->dp_iommu_win = NULL;
	dma->dp_iommu_nwin = 0;
}

/*
 * Undo rootnex_iommu_bind().  If the mapping cannot be undone everything
 * is left as it is.  The wait for the IOMMU sleeps unless the caller is
 * an interrupt.
 */
int
rootnex_iommu_unbind(rootnex_dma_t *dma)
{
	if (dma->dp_iommu_len == 0)
		return (DDI_SUCCESS);

	if (rootnex_iommu_ops->rio_unmap(dma->dp_iommu, dma->dp_iommu_iova,
	    dma->dp_iommu_len,
	    !servicing_interrupt() && !ddi_in_panic()) != 0) {
		return (DDI_FAILURE);
	}

	rootnex_iommu_free(dma);
	dma->dp_iommu_len = 0;
	return (DDI_SUCCESS);
}

/*
 * Map the buffer of a bind through the IOMMU and make the cookies the
 * driver sees.  Returns DDI_DMA_MAPPED, or DDI_DMA_PARTIAL_MAP if there
 * is more than one window, which only a DDI_DMA_PARTIAL bind may have.
 * If this fails and dp_iommu_len is not 0, the mapping could not be
 * undone and the handle has to stay bound.
 */
int
rootnex_iommu_bind(ddi_dma_impl_t *hp, struct ddi_dma_req *dmareq, int kmflag)
{
	rootnex_dma_t *dma = hp->dmai_private;
	rootnex_sglinfo_t *sinfo = &dma->dp_sglinfo;
	ddi_dma_attr_t attr = hp->dmai_attr;
	rootnex_iommu_lim_t lim = {
		.ril_seg = attr.dma_attr_seg,
		.ril_maxcookie = sinfo->si_max_cookie_size,
		.ril_maxxfer = dma->dp_maxxfer,
		.ril_granular = MAX(attr.dma_attr_granular, 1),
		.ril_sgllen = (uint_t)attr.dma_attr_sgllen
	};
	uint64_t size = dma->dp_dma.dmao_size;
	ddi_dma_cookie_t *cookies = &dma->dp_iommu_cookie;
	rootnex_iommu_win_t *wins = NULL;
	uint_t n, nwin;
	uint64_t iova;
	int e;

	if (sinfo->si_copybuf_req != 0 || lim.ril_sgllen == 0 ||
	    lim.ril_maxcookie == 0 || lim.ril_maxxfer == 0) {
		return (DDI_DMA_NOMAPPING);
	}

	/* The whole transfer has to lie below the segment boundary. */
	if (attr.dma_attr_flags & _DDI_DMA_BOUNCE_ON_SEG) {
		attr.dma_attr_addr_hi = MIN(attr.dma_attr_addr_hi,
		    attr.dma_attr_seg);
	}

	switch (rootnex_iommu_ops->rio_map(dma->dp_iommu, dma->dp_cookies,
	    sinfo->si_sgl_size, &attr, dmareq->dmar_flags, kmflag == KM_SLEEP,
	    &iova)) {
	case 0:
		break;
	case ENOMEM:
	case ENOSPC:
	case EAGAIN:
		return (DDI_DMA_NORESOURCES);
	case EIO:
		/* A partial mapping that could not be undone. */
		dma->dp_iommu_iova = UINT64_MAX;
		dma->dp_iommu_len = size;
		return (DDI_DMA_NOMAPPING);
	default:
		return (DDI_DMA_NOMAPPING);
	}
	dma->dp_iommu_iova = iova;
	dma->dp_iommu_len = size;

	e = rootnex_iommu_cut(iova, size, &lim, NULL, NULL, &n, &nwin);
	if (e == DDI_DMA_MAPPED && nwin > 1 &&
	    !(dmareq->dmar_flags & DDI_DMA_PARTIAL)) {
		e = DDI_DMA_TOOBIG;
	}
	if (e == DDI_DMA_MAPPED && n > 1 && (cookies = kmem_alloc(
	    n * sizeof (ddi_dma_cookie_t), kmflag)) == NULL) {
		e = DDI_DMA_NORESOURCES;
	}
	if (e == DDI_DMA_MAPPED && nwin > 1 && (wins = kmem_alloc(
	    nwin * sizeof (rootnex_iommu_win_t), kmflag)) == NULL) {
		e = DDI_DMA_NORESOURCES;
	}

	if (e != DDI_DMA_MAPPED) {
		if (cookies != NULL && cookies != &dma->dp_iommu_cookie)
			kmem_free(cookies, n * sizeof (ddi_dma_cookie_t));
		(void) rootnex_iommu_unbind(dma);
		return (e);
	}

	(void) rootnex_iommu_cut(iova, size, &lim, cookies, wins, &n, &nwin);
	dma->dp_iommu_cookies = cookies;
	dma->dp_iommu_ncookies = n;
	dma->dp_iommu_win = wins;
	dma->dp_iommu_nwin = (wins != NULL) ? nwin : 0;
	hp->dmai_nwin = nwin;

	return (nwin > 1 ? DDI_DMA_PARTIAL_MAP : DDI_DMA_MAPPED);
}

/*
 * The offset, size and cookies of a window of a translated bind.
 */
void
rootnex_iommu_getwin(rootnex_dma_t *dma, uint_t win, off_t *offp,
    size_t *lenp, ddi_dma_cookie_t **cookiesp, uint_t *ccountp)
{
	if (dma->dp_iommu_win == NULL) {
		*offp = 0;
		*lenp = dma->dp_iommu_len;
		*cookiesp = dma->dp_iommu_cookies;
		*ccountp = dma->dp_iommu_ncookies;
	} else {
		const rootnex_iommu_win_t *w = &dma->dp_iommu_win[win];

		*offp = w->riw_off;
		*lenp = w->riw_size;
		*cookiesp = dma->dp_iommu_cookies + w->riw_first;
		*ccountp = w->riw_count;
	}
}
