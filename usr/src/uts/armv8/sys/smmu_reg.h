/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2020 Ruslan Bukin <br@bsdpad.com>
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

#ifndef _SYS_SMMU_REG_H
#define	_SYS_SMMU_REG_H

/*
 * Arm SMMUv3 registers, commands and stream table entries (IHI 0070).
 */

#ifdef __cplusplus
extern "C" {
#endif

/* Register pages 0 and 1. */
#define	SMMU_REG_SIZE			0x20000

#define	SMMU_IDR0			0x000
#define	SMMU_IDR0_ST_LEVEL(r)		(((r) >> 27) & 0x3)
#define	SMMU_IDR0_ST_LEVEL_2		0x1
#define	SMMU_IDR0_TERM_MODEL		(1U << 26)
#define	SMMU_IDR0_STALL_MODEL(r)	(((r) >> 24) & 0x3)
#define	SMMU_IDR0_STALL_FORCED		0x2
#define	SMMU_IDR0_TTENDIAN(r)		(((r) >> 21) & 0x3)
#define	SMMU_IDR0_TTENDIAN_MIXED	0x0
#define	SMMU_IDR0_TTENDIAN_LITTLE	0x2
#define	SMMU_IDR0_VATOS			(1U << 20)
#define	SMMU_IDR0_CD2L			(1U << 19)
#define	SMMU_IDR0_VMID16		(1U << 18)
#define	SMMU_IDR0_VMW			(1U << 17)
#define	SMMU_IDR0_PRI			(1U << 16)
#define	SMMU_IDR0_ATOS			(1U << 15)
#define	SMMU_IDR0_SEV			(1U << 14)
#define	SMMU_IDR0_MSI			(1U << 13)
#define	SMMU_IDR0_ASID16		(1U << 12)
#define	SMMU_IDR0_NS1ATS		(1U << 11)
#define	SMMU_IDR0_ATS			(1U << 10)
#define	SMMU_IDR0_HYP			(1U << 9)
#define	SMMU_IDR0_DORMHINT		(1U << 8)
#define	SMMU_IDR0_HTTU(r)		(((r) >> 6) & 0x3)
#define	SMMU_IDR0_BTM			(1U << 5)
#define	SMMU_IDR0_COHACC		(1U << 4)
#define	SMMU_IDR0_TTF(r)		(((r) >> 2) & 0x3)
#define	SMMU_IDR0_TTF_AA64		0x2
#define	SMMU_IDR0_S1P			(1U << 1)
#define	SMMU_IDR0_S2P			(1U << 0)

#define	SMMU_IDR1			0x004
#define	SMMU_IDR1_TABLES_PRESET		(1U << 30)
#define	SMMU_IDR1_QUEUES_PRESET		(1U << 29)
#define	SMMU_IDR1_REL			(1U << 28)
#define	SMMU_IDR1_ATTR_TYPES_OVR	(1U << 27)
#define	SMMU_IDR1_ATTR_PERMS_OVR	(1U << 26)
#define	SMMU_IDR1_CMDQS(r)		(((r) >> 21) & 0x1f)
#define	SMMU_IDR1_EVENTQS(r)		(((r) >> 16) & 0x1f)
#define	SMMU_IDR1_PRIQS(r)		(((r) >> 11) & 0x1f)
#define	SMMU_IDR1_SSIDSIZE(r)		(((r) >> 6) & 0x1f)
#define	SMMU_IDR1_SIDSIZE(r)		((r) & 0x3f)

#define	SMMU_IDR2			0x008
#define	SMMU_IDR3			0x00c
#define	SMMU_IDR3_RIL			(1U << 10)
#define	SMMU_IDR4			0x010
#define	SMMU_IDR5			0x014
#define	SMMU_IDR5_STALL_MAX(r)		(((r) >> 16) & 0xffff)
#define	SMMU_IDR5_VAX(r)		(((r) >> 10) & 0x3)
#define	SMMU_IDR5_GRAN64K		(1U << 6)
#define	SMMU_IDR5_GRAN16K		(1U << 5)
#define	SMMU_IDR5_GRAN4K		(1U << 4)
#define	SMMU_IDR5_OAS(r)		((r) & 0x7)

#define	SMMU_IIDR			0x018
#define	SMMU_AIDR			0x01c
#define	SMMU_AIDR_MINOR(r)		((r) & 0xf)
#define	SMMU_AIDR_MAJOR(r)		(((r) >> 4) & 0xf)

#define	SMMU_CR0			0x020
#define	SMMU_CR0_ATSCHK			(1U << 4)
#define	SMMU_CR0_CMDQEN			(1U << 3)
#define	SMMU_CR0_EVENTQEN		(1U << 2)
#define	SMMU_CR0_PRIQEN			(1U << 1)
#define	SMMU_CR0_SMMUEN			(1U << 0)
#define	SMMU_CR0ACK			0x024

#define	SMMU_CR1			0x028
#define	SMMU_CR1_TABLE_SH_IS		(0x3U << 10)
#define	SMMU_CR1_TABLE_OC_WB		(0x1U << 8)
#define	SMMU_CR1_TABLE_IC_WB		(0x1U << 6)
#define	SMMU_CR1_QUEUE_SH_IS		(0x3U << 4)
#define	SMMU_CR1_QUEUE_OC_WB		(0x1U << 2)
#define	SMMU_CR1_QUEUE_IC_WB		(0x1U << 0)

#define	SMMU_CR2			0x02c
#define	SMMU_CR2_PTM			(1U << 2)
#define	SMMU_CR2_RECINVSID		(1U << 1)
#define	SMMU_CR2_E2H			(1U << 0)

#define	SMMU_STATUSR			0x040
#define	SMMU_GBPA			0x044
#define	SMMU_GBPA_UPDATE		(1U << 31)
#define	SMMU_GBPA_ABORT			(1U << 20)
#define	SMMU_GBPA_INSTCFG(r)		(((r) >> 18) & 0x3)
#define	SMMU_GBPA_PRIVCFG(r)		(((r) >> 16) & 0x3)
#define	SMMU_GBPA_SHCFG(r)		(((r) >> 12) & 0x3)
#define	SMMU_GBPA_ALLOCCFG(r)		(((r) >> 8) & 0xf)
#define	SMMU_GBPA_MTCFG(r)		(((r) >> 4) & 0x1)
#define	SMMU_GBPA_MEMATTR(r)		((r) & 0xf)

#define	SMMU_IRQ_CTRL			0x050
#define	SMMU_IRQ_CTRL_EVENTQ_IRQEN	(1U << 2)
#define	SMMU_IRQ_CTRL_PRIQ_IRQEN	(1U << 1)
#define	SMMU_IRQ_CTRL_GERROR_IRQEN	(1U << 0)
#define	SMMU_IRQ_CTRLACK		0x054

#define	SMMU_GERROR			0x060
#define	SMMU_GERROR_SFM_ERR		(1U << 8)
#define	SMMU_GERROR_MSI_GERROR_ABT_ERR	(1U << 7)
#define	SMMU_GERROR_MSI_PRIQ_ABT_ERR	(1U << 6)
#define	SMMU_GERROR_MSI_EVENTQ_ABT_ERR	(1U << 5)
#define	SMMU_GERROR_MSI_CMDQ_ABT_ERR	(1U << 4)
#define	SMMU_GERROR_PRIQ_ABT_ERR	(1U << 3)
#define	SMMU_GERROR_EVENTQ_ABT_ERR	(1U << 2)
#define	SMMU_GERROR_CMDQ_ERR		(1U << 0)
#define	SMMU_GERROR_ALL			0x1fdU
#define	SMMU_GERRORN			0x064

#define	SMMU_GERROR_IRQ_CFG0		0x068
#define	SMMU_GERROR_IRQ_CFG1		0x070
#define	SMMU_GERROR_IRQ_CFG2		0x074

#define	SMMU_STRTAB_BASE		0x080
#define	SMMU_STRTAB_BASE_RA		(1ULL << 62)
#define	SMMU_STRTAB_BASE_ADDR		0x000fffffffffffc0ULL
#define	SMMU_STRTAB_BASE_CFG		0x088
#define	SMMU_STRTAB_BASE_CFG_FMT_LINEAR	(0x0U << 16)
#define	SMMU_STRTAB_BASE_CFG_FMT_2LVL	(0x1U << 16)
#define	SMMU_STRTAB_BASE_CFG_SPLIT(n)	((uint32_t)(n) << 6)
#define	SMMU_STRTAB_BASE_CFG_LOG2SIZE(n)	((uint32_t)(n))

#define	SMMU_CMDQ_BASE			0x090
#define	SMMU_CMDQ_PROD			0x098
#define	SMMU_CMDQ_CONS			0x09c
#define	SMMU_CMDQ_CONS_ERR(r)		(((r) >> 24) & 0x7f)
#define	SMMU_CMDQ_ERR_NONE		0x0
#define	SMMU_CMDQ_ERR_ILL		0x1
#define	SMMU_CMDQ_ERR_ABT		0x2
#define	SMMU_CMDQ_ERR_ATC_INV_SYNC	0x3

#define	SMMU_EVENTQ_BASE		0x0a0
#define	SMMU_EVENTQ_PROD		0x100a8
#define	SMMU_EVENTQ_CONS		0x100ac
#define	SMMU_EVENTQ_IRQ_CFG0		0x0b0
#define	SMMU_EVENTQ_IRQ_CFG1		0x0b8
#define	SMMU_EVENTQ_IRQ_CFG2		0x0bc

#define	SMMU_Q_BASE_RWA			(1ULL << 62)
#define	SMMU_Q_BASE_ADDR		0x000fffffffffffe0ULL
#define	SMMU_Q_BASE_LOG2SIZE(n)		((uint64_t)(n))
#define	SMMU_Q_OVFLG			(1U << 31)

/*
 * Commands are two 64-bit words.
 */
#define	SMMU_CMD_WORDS			2
#define	SMMU_CMD_SIZE			(SMMU_CMD_WORDS * sizeof (uint64_t))

#define	SMMU_CMD_PREFETCH_CONFIG	0x01
#define	SMMU_CMD_CFGI_STE		0x03
#define	SMMU_CMD_CFGI_STE_RANGE		0x04
#define	SMMU_CMD_CFGI_CD		0x05
#define	SMMU_CMD_CFGI_CD_ALL		0x06
#define	SMMU_CMD_TLBI_NH_ALL		0x10
#define	SMMU_CMD_TLBI_NH_ASID		0x11
#define	SMMU_CMD_TLBI_NH_VA		0x12
#define	SMMU_CMD_TLBI_EL2_ALL		0x20
#define	SMMU_CMD_TLBI_S12_VMALL		0x28
#define	SMMU_CMD_TLBI_NSNH_ALL		0x30
#define	SMMU_CMD_SYNC			0x46

#define	SMMU_CMD_CFGI_0_SID(s)		((uint64_t)(s) << 32)
#define	SMMU_CMD_CFGI_1_LEAF		(1ULL << 0)
/* A CFGI_STE_RANGE of 2^(Range + 1) StreamIDs; 31 is every StreamID. */
#define	SMMU_CMD_CFGI_1_RANGE_ALL	31ULL
#define	SMMU_CMD_SYNC_0_CS_NONE		(0x0ULL << 12)
#define	SMMU_CMD_ATC_INV		0x40

/* ATC_INV names a substream only when SSV is set; CFGI_CD always does. */
#define	SMMU_CMD_ATC_0_SSV		(1ULL << 11)
#define	SMMU_CMD_0_SSID(s)		((uint64_t)(s) << 12)
#define	SMMU_CMD_0_SID(s)		((uint64_t)(s) << 32)

#define	SMMU_CMD_TLBI_0_NUM(n)		((uint64_t)(n) << 12)
#define	SMMU_CMD_TLBI_0_SCALE(n)	((uint64_t)(n) << 20)
#define	SMMU_CMD_TLBI_0_ASID(a)		((uint64_t)(a) << 48)
#define	SMMU_CMD_TLBI_1_LEAF		(1ULL << 0)
#define	SMMU_CMD_TLBI_1_TG_4K		(0x1ULL << 10)
#define	SMMU_CMD_TLBI_1_ADDR		0xfffffffffffff000ULL

#define	SMMU_CMD_ATC_0_GLOBAL		(1ULL << 9)
/* An ATC_INV covers 2^Size 4KB pages; 52 is every address. */
#define	SMMU_CMD_ATC_1_SIZE(n)		((uint64_t)(n))
#define	SMMU_CMD_ATC_1_SIZE_ALL		52
#define	SMMU_CMD_ATC_1_ADDR		0xfffffffffffff000ULL

/*
 * Events are four 64-bit words.
 */
#define	SMMU_EVT_WORDS			4
#define	SMMU_EVT_SIZE			(SMMU_EVT_WORDS * sizeof (uint64_t))
#define	SMMU_EVT_0_TYPE(w)		((uint8_t)((w) & 0xff))
#define	SMMU_EVT_0_SID(w)		((uint32_t)((w) >> 32))

#define	SMMU_EVT_F_UUT			0x01
#define	SMMU_EVT_C_BAD_STREAMID		0x02
#define	SMMU_EVT_F_STE_FETCH		0x03
#define	SMMU_EVT_C_BAD_STE		0x04
#define	SMMU_EVT_F_BAD_ATS_TREQ		0x05
#define	SMMU_EVT_F_STREAM_DISABLED	0x06
#define	SMMU_EVT_F_TRANSL_FORBIDDEN	0x07
#define	SMMU_EVT_C_BAD_SUBSTREAMID	0x08
#define	SMMU_EVT_F_CD_FETCH		0x09
#define	SMMU_EVT_C_BAD_CD		0x0a
#define	SMMU_EVT_F_WALK_EABT		0x0b
#define	SMMU_EVT_F_TRANSLATION		0x10
#define	SMMU_EVT_F_ADDR_SIZE		0x11
#define	SMMU_EVT_F_ACCESS		0x12
#define	SMMU_EVT_F_PERMISSION		0x13
#define	SMMU_EVT_F_TLB_CONFLICT		0x20
#define	SMMU_EVT_F_CFG_CONFLICT		0x21
#define	SMMU_EVT_E_PAGE_REQUEST		0x24
#define	SMMU_EVT_F_VMS_FETCH		0x25

/*
 * Stream table.  A level 1 descriptor is one 64-bit word and a stream
 * table entry is eight.
 */
#define	SMMU_L1STD_SIZE			sizeof (uint64_t)
#define	SMMU_L1STD_L2PTR		0x000fffffffffffc0ULL
#define	SMMU_L1STD_SPAN(n)		((uint64_t)(n))

#define	SMMU_STE_WORDS			8
#define	SMMU_STE_SIZE			(SMMU_STE_WORDS * sizeof (uint64_t))

#define	SMMU_STE0_VALID			(1ULL << 0)
#define	SMMU_STE0_CONFIG		(0x7ULL << 1)
#define	SMMU_STE0_CONFIG_ABORT		(0x0ULL << 1)
#define	SMMU_STE0_CONFIG_BYPASS		(0x4ULL << 1)
#define	SMMU_STE0_CONFIG_S1_TRANS	(0x5ULL << 1)
#define	SMMU_STE0_CONFIG_S2_TRANS	(0x6ULL << 1)
#define	SMMU_STE0_CONFIG_ALL_TRANS	(0x7ULL << 1)

#define	SMMU_STE0_S1CONTEXTPTR		0x000fffffffffffc0ULL

#define	SMMU_STE1_S1CIR_WBRA		(0x1ULL << 2)
#define	SMMU_STE1_S1COR_WBRA		(0x1ULL << 4)
#define	SMMU_STE1_S1CSH_IS		(0x3ULL << 6)
#define	SMMU_STE1_S1STALLD		(1ULL << 27)
#define	SMMU_STE1_EATS			(0x3ULL << 28)
#define	SMMU_STE1_EATS_ABORT		(0x0ULL << 28)
#define	SMMU_STE1_EATS_FULL		(0x1ULL << 28)
#define	SMMU_STE1_MEMATTR(n)		((uint64_t)(n) << 32)
#define	SMMU_STE1_MTCFG(n)		((uint64_t)(n) << 36)
#define	SMMU_STE1_ALLOCCFG(n)		((uint64_t)(n) << 37)
#define	SMMU_STE1_SHCFG(n)		((uint64_t)(n) << 44)
#define	SMMU_STE1_PRIVCFG(n)		((uint64_t)(n) << 48)
#define	SMMU_STE1_INSTCFG(n)		((uint64_t)(n) << 50)

/*
 * Context descriptor: eight 64-bit words.
 */
#define	SMMU_CD_WORDS			8
#define	SMMU_CD_SIZE			(SMMU_CD_WORDS * sizeof (uint64_t))

#define	SMMU_CD0_T0SZ(n)		((uint64_t)(n))
#define	SMMU_CD0_TG0_4K			(0x0ULL << 6)
#define	SMMU_CD0_IR0_WBWA		(0x1ULL << 8)
#define	SMMU_CD0_OR0_WBWA		(0x1ULL << 10)
#define	SMMU_CD0_SH0_IS			(0x3ULL << 12)
#define	SMMU_CD0_EPD1			(1ULL << 30)
#define	SMMU_CD0_VALID			(1ULL << 31)
#define	SMMU_CD0_IPS(n)			((uint64_t)(n) << 32)
#define	SMMU_CD0_AA64			(1ULL << 41)
#define	SMMU_CD0_HD			(1ULL << 42)
#define	SMMU_CD0_HA			(1ULL << 43)
#define	SMMU_CD0_S			(1ULL << 44)
#define	SMMU_CD0_R			(1ULL << 45)
#define	SMMU_CD0_A			(1ULL << 46)
#define	SMMU_CD0_ASET			(1ULL << 47)
#define	SMMU_CD0_ASID(a)		((uint64_t)(a) << 48)
#define	SMMU_CD1_TTB0			0x000ffffffffffff0ULL

/*
 * Stage 1 translation table descriptors, 4KB granule (DDI 0487, D8.3).
 */
#define	SMMU_PTE_VALID			(1ULL << 0)
#define	SMMU_PTE_TABLE			(0x3ULL << 0)
#define	SMMU_PTE_PAGE			(0x3ULL << 0)
#define	SMMU_PTE_BLOCK			(0x1ULL << 0)
#define	SMMU_PTE_ATTRINDX(n)		((uint64_t)(n) << 2)
#define	SMMU_PTE_AP_UNPRIV		(1ULL << 6)
#define	SMMU_PTE_AP_RDONLY		(1ULL << 7)
#define	SMMU_PTE_SH_IS			(0x3ULL << 8)
#define	SMMU_PTE_AF			(1ULL << 10)
#define	SMMU_PTE_NG			(1ULL << 11)
#define	SMMU_PTE_ADDR			0x0000fffffffff000ULL
#define	SMMU_PTE_PXN			(1ULL << 53)
#define	SMMU_PTE_UXN			(1ULL << 54)

/* MAIR attribute 0 is normal write-back memory and 1 is device memory. */
#define	SMMU_MAIR_NORMAL		0
#define	SMMU_MAIR_DEVICE		1
#define	SMMU_MAIR			0x04ffULL

#ifdef __cplusplus
}
#endif

#endif /* _SYS_SMMU_REG_H */
