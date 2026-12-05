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

#ifndef _SYS_HYPREGS_H
#define	_SYS_HYPREGS_H

/*
 * Fields of the EL2 system registers used by a hypervisor that runs with
 * HCR_EL2.E2H set. HCR_EL2, CNTHCTL_EL2 and CPTR_EL2 are in
 * <sys/controlregs.h>, and ESR_EL2 has the ESR_EL1 layout in <sys/trap.h>.
 */

#if !defined(_ASM)
#include <sys/bitext.h>
#include <sys/types.h>
#include <asm/hypregs.h>

#ifdef	__cplusplus
extern "C" {
#endif

/*
 * Virtualization Translation Control Register
 */
#define	VTCR_EL2_SL2		(0x1ul << 33)
#define	VTCR_EL2_DS		(0x1ul << 32)
#define	VTCR_EL2_RES1		(0x1ul << 31)
#define	VTCR_EL2_NSA		(0x1ul << 30)
#define	VTCR_EL2_NSW		(0x1ul << 29)
#define	VTCR_EL2_HD		(0x1ul << 22)
#define	VTCR_EL2_HA		(0x1ul << 21)
#define	VTCR_EL2_VS		(0x1ul << 19)
#define	VTCR_EL2_PS_SHIFT	16
#define	VTCR_EL2_PS_MASK	(0x7ul << VTCR_EL2_PS_SHIFT)
/* takes an ID_AA64MMFR0_EL1.PARange value */
#define	VTCR_EL2_PS(pa)		\
	(((uint64_t)(pa) << VTCR_EL2_PS_SHIFT) & VTCR_EL2_PS_MASK)
#define	VTCR_EL2_TG0_4K		(0x0ul << 14)
#define	VTCR_EL2_TG0_64K	(0x1ul << 14)
#define	VTCR_EL2_TG0_16K	(0x2ul << 14)
#define	VTCR_EL2_SH0_NSH	(0x0ul << 12)
#define	VTCR_EL2_SH0_OSH	(0x2ul << 12)
#define	VTCR_EL2_SH0_ISH	(0x3ul << 12)
#define	VTCR_EL2_ORGN0_NC	(0x0ul << 10)
#define	VTCR_EL2_ORGN0_WBWA	(0x1ul << 10)
#define	VTCR_EL2_ORGN0_WT	(0x2ul << 10)
#define	VTCR_EL2_ORGN0_WBNA	(0x3ul << 10)
#define	VTCR_EL2_IRGN0_NC	(0x0ul << 8)
#define	VTCR_EL2_IRGN0_WBWA	(0x1ul << 8)
#define	VTCR_EL2_IRGN0_WT	(0x2ul << 8)
#define	VTCR_EL2_IRGN0_WBNA	(0x3ul << 8)
/* starting level for the 4K granule; other granules encode SL0 differently */
#define	VTCR_EL2_SL0_4K_L2	(0x0ul << 6)
#define	VTCR_EL2_SL0_4K_L1	(0x1ul << 6)
#define	VTCR_EL2_SL0_4K_L0	(0x2ul << 6)
#define	VTCR_EL2_SL0_4K_L3	(0x3ul << 6)
#define	VTCR_EL2_SL0_MASK	(0x3ul << 6)
#define	VTCR_EL2_T0SZ_MASK	(0x3ful << 0)
#define	VTCR_EL2_T0SZ(x)	((uint64_t)(x) & VTCR_EL2_T0SZ_MASK)

/*
 * Virtualization Translation Table Base Register
 */
#define	VTTBR_VMID_SHIFT	48
#define	VTTBR_VMID_MASK		(0xfffful << VTTBR_VMID_SHIFT)
#define	VTTBR_VMID(vmid)	\
	(((uint64_t)(vmid) << VTTBR_VMID_SHIFT) & VTTBR_VMID_MASK)
#define	VTTBR_BADDR_MASK	0x0000fffffffffffeul
#define	VTTBR_CNP		(0x1ul << 0)

/*
 * Hypervisor IPA Fault Address Register
 */
#define	HPFAR_EL2_NS		(0x1ul << 63)
#define	HPFAR_EL2_FIPA_MASK	0x0000fffffffffff0ul
#define	HPFAR_EL2_IPA(hpfar)	(((hpfar) & HPFAR_EL2_FIPA_MASK) << 8)

/*
 * Extended Hypervisor Configuration Register
 */
#define	HCRX_SRMASKEn		(0x1ul << 26)
#define	HCRX_PACMEn		(0x1ul << 24)
#define	HCRX_EnFPM		(0x1ul << 23)
#define	HCRX_GCSEn		(0x1ul << 22)
#define	HCRX_EnIDCP128		(0x1ul << 21)
#define	HCRX_EnSDERR		(0x1ul << 20)
#define	HCRX_TMEA		(0x1ul << 19)
#define	HCRX_EnSNERR		(0x1ul << 18)
#define	HCRX_D128En		(0x1ul << 17)
#define	HCRX_PTTWI		(0x1ul << 16)
#define	HCRX_SCTLR2En		(0x1ul << 15)
#define	HCRX_TCR2En		(0x1ul << 14)
#define	HCRX_MSCEn		(0x1ul << 11)
#define	HCRX_MCE2		(0x1ul << 10)
#define	HCRX_CMOW		(0x1ul << 9)
#define	HCRX_VFNMI		(0x1ul << 8)
#define	HCRX_VINMI		(0x1ul << 7)
#define	HCRX_TALLINT		(0x1ul << 6)
#define	HCRX_SMPME		(0x1ul << 5)
#define	HCRX_FGTnXS		(0x1ul << 4)
#define	HCRX_FnXS		(0x1ul << 3)
#define	HCRX_EnASR		(0x1ul << 2)
#define	HCRX_EnALS		(0x1ul << 1)
#define	HCRX_EnAS0		(0x1ul << 0)

/*
 * Interrupt Controller Hyp Control Register
 */
#define	ICH_HCR_EOICOUNT_SHIFT	27
#define	ICH_HCR_EOICOUNT_MASK	(0x1ful << ICH_HCR_EOICOUNT_SHIFT)
#define	ICH_HCR_DVIM		(0x1ul << 15)
#define	ICH_HCR_TDIR		(0x1ul << 14)
#define	ICH_HCR_TSEI		(0x1ul << 13)
#define	ICH_HCR_TALL1		(0x1ul << 12)
#define	ICH_HCR_TALL0		(0x1ul << 11)
#define	ICH_HCR_TC		(0x1ul << 10)
#define	ICH_HCR_vSGIEOICount	(0x1ul << 8)
#define	ICH_HCR_VGrp1DIE	(0x1ul << 7)
#define	ICH_HCR_VGrp1EIE	(0x1ul << 6)
#define	ICH_HCR_VGrp0DIE	(0x1ul << 5)
#define	ICH_HCR_VGrp0EIE	(0x1ul << 4)
#define	ICH_HCR_NPIE		(0x1ul << 3)
#define	ICH_HCR_LRENPIE		(0x1ul << 2)
#define	ICH_HCR_UIE		(0x1ul << 1)
#define	ICH_HCR_En		(0x1ul << 0)

/*
 * Interrupt Controller VGIC Type Register
 */
#define	ICH_VTR_NUM_PRIBITS(vtr)	(bitx64(vtr, 31, 29) + 1)
#define	ICH_VTR_NUM_PREBITS(vtr)	(bitx64(vtr, 28, 26) + 1)
#define	ICH_VTR_IDBITS(vtr)		bitx64(vtr, 25, 23)
#define	ICH_VTR_IDBITS_16		0x0
#define	ICH_VTR_IDBITS_24		0x1
#define	ICH_VTR_SEIS			(0x1ul << 22)
#define	ICH_VTR_A3V			(0x1ul << 21)
#define	ICH_VTR_nV4			(0x1ul << 20)
#define	ICH_VTR_TDS			(0x1ul << 19)
#define	ICH_VTR_DVIM			(0x1ul << 18)
#define	ICH_VTR_FLAGS			(ICH_VTR_SEIS | ICH_VTR_A3V | \
	ICH_VTR_nV4 | ICH_VTR_TDS | ICH_VTR_DVIM)
#define	ICH_VTR_NUM_LRS(vtr)		(bitx64(vtr, 4, 0) + 1)

/*
 * Interrupt Controller Virtual Machine Control Register
 */
#define	ICH_VMCR_VPMR_SHIFT	24
#define	ICH_VMCR_VPMR_MASK	(0xfful << ICH_VMCR_VPMR_SHIFT)
#define	ICH_VMCR_VBPR0_SHIFT	21
#define	ICH_VMCR_VBPR0_MASK	(0x7ul << ICH_VMCR_VBPR0_SHIFT)
#define	ICH_VMCR_VBPR1_SHIFT	18
#define	ICH_VMCR_VBPR1_MASK	(0x7ul << ICH_VMCR_VBPR1_SHIFT)
#define	ICH_VMCR_VEOIM		(0x1ul << 9)
#define	ICH_VMCR_VCBPR		(0x1ul << 4)
#define	ICH_VMCR_VFIQEn		(0x1ul << 3)
#define	ICH_VMCR_VAckCtl	(0x1ul << 2)
#define	ICH_VMCR_VENG1		(0x1ul << 1)
#define	ICH_VMCR_VENG0		(0x1ul << 0)

/*
 * Interrupt Controller Maintenance Interrupt State Register
 */
#define	ICH_MISR_VGrp1D		(0x1ul << 7)
#define	ICH_MISR_VGrp1E		(0x1ul << 6)
#define	ICH_MISR_VGrp0D		(0x1ul << 5)
#define	ICH_MISR_VGrp0E		(0x1ul << 4)
#define	ICH_MISR_NP		(0x1ul << 3)
#define	ICH_MISR_LRENP		(0x1ul << 2)
#define	ICH_MISR_U		(0x1ul << 1)
#define	ICH_MISR_EOI		(0x1ul << 0)

/*
 * Interrupt Controller List Registers
 */
#define	ICH_LR_STATE_SHIFT	62
#define	ICH_LR_STATE_MASK	(0x3ul << ICH_LR_STATE_SHIFT)
#define	ICH_LR_STATE_INVALID	(0x0ul << ICH_LR_STATE_SHIFT)
#define	ICH_LR_STATE_PENDING	(0x1ul << ICH_LR_STATE_SHIFT)
#define	ICH_LR_STATE_ACTIVE	(0x2ul << ICH_LR_STATE_SHIFT)
#define	ICH_LR_STATE_PEND_ACT	(0x3ul << ICH_LR_STATE_SHIFT)
#define	ICH_LR_HW		(0x1ul << 61)
#define	ICH_LR_GROUP		(0x1ul << 60)
#define	ICH_LR_PRIORITY_SHIFT	48
#define	ICH_LR_PRIORITY_MASK	(0xfful << ICH_LR_PRIORITY_SHIFT)
#define	ICH_LR_PINTID_SHIFT	32
#define	ICH_LR_PINTID_MASK	(0x1ffful << ICH_LR_PINTID_SHIFT)
/* valid when ICH_LR_HW is clear */
#define	ICH_LR_EOI		(0x1ul << 41)
#define	ICH_LR_VINTID_MASK	0x00000000fffffffful

#ifdef	__cplusplus
}
#endif

#endif	/* !_ASM */

#endif	/* _SYS_HYPREGS_H */
