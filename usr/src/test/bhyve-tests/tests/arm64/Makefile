#
# This file and its contents are supplied under the terms of the
# Common Development and Distribution License ("CDDL"), version 1.0.
# You may only use this file in accordance with the terms of version
# 1.0 of the CDDL.
#
# A full copy of the text of the CDDL should have accompanied this
# source.  A copy of the CDDL is also available via the Internet at
# http://www.illumos.org/license/CDDL.
#

#
# Copyright 2026 Edgecast Cloud LLC.
#

include $(SRC)/cmd/Makefile.cmd
include $(SRC)/cmd/Makefile.cmd.64
include $(SRC)/test/Makefile.com

PROG =	mmio_hvc \
	suspend_spin \
	vmid_rollover \
	smc_exit \
	tpidr_isolation \
	sysreg_id \
	sysreg_undef \
	inject_abort \
	icache_resync \
	smccc \
	vtimer_poll \
	ptimer_poll \
	vtimer_wfi \
	vgic_timer \
	vgic_spi_kick \
	vgic_priority \
	vgic_wfi_wake \
	vgic_isolation \
	vgic_range \
	vgic_icc_traps \
	psci_cpu_on \
	sgi_delivery \
	sgi_storm \
	smp_isolation \
	smp_teardown

# Tests that run bhyve itself, with the payload as its bootrom.
BHYVE_PROG =	bar_relocate \
		bootrom_fdt

PAYLOADS = $(PROG) $(BHYVE_PROG)

# Tests that run no guest code, so carry no payload.
NOPAYLOAD =	viona_ring_order \
		viona_zone

# Scripts, run with a bhyve zone in the ready state.
SCRIPTS =	brand_bootrom brand_virtio

COMMON_OBJS =	in_guest.o timer_common.o smp_common.o

CLEANFILES =	$(COMMON_OBJS) payload_start.o \
		$(PAYLOADS:%=payload_%) \
		$(PAYLOADS:%=payload_%.o) \
		$(PAYLOADS:%=pobj_%.o) \
		$(PAYLOADS:%=pobj_%.s)
CLOBBERFILES =	$(PROG) $(BHYVE_PROG) $(NOPAYLOAD)

ROOTOPTPKG = $(ROOT)/opt/bhyve-tests
TESTDIR = $(ROOTOPTPKG)/tests/arm64

CMDS = $(PROG:%=$(TESTDIR)/%) $(BHYVE_PROG:%=$(TESTDIR)/%) \
	$(NOPAYLOAD:%=$(TESTDIR)/%) $(SCRIPTS:%=$(TESTDIR)/%)
$(CMDS) := FILEMODE = 0555

CSTD =		$(CSTD_GNU99)
CPPFLAGS =	$(CPPFLAGS.master) -I$(SRC)/uts/aarch64 \
		-I$(SRC)/lib/libvmmapi/aarch64
# viona's ioctl interface and the virtio ring layout are shared with x86.
$(NOPAYLOAD) :=	CPPFLAGS += -I$(SRC)/uts/intel -I$(SRC)/uts/common/io/virtio
ASFLAGS +=	-D_ASM
ASFLAGS64 +=	-D_ASM

$(PROG) :=	LDLIBS += -lvmmapi
$(BHYVE_PROG) :=	LDLIBS += -lvmmapi
suspend_spin :=	LDLIBS += -lpthread
vgic_spi_kick :=	LDLIBS += -lpthread
vgic_wfi_wake :=	LDLIBS += -lpthread
psci_cpu_on :=	LDLIBS += -lpthread
sgi_delivery :=	LDLIBS += -lpthread
sgi_storm :=	LDLIBS += -lpthread
smp_isolation :=	LDLIBS += -lpthread
smp_teardown :=	LDLIBS += -lpthread
$(NOPAYLOAD) :=	LDLIBS += -lvmmapi -ldladm
viona_ring_order :=	LDLIBS += -ldlpi -lpthread -lsocket
viona_zone :=	LDLIBS += -lcontract

all: $(PROG) $(BHYVE_PROG) $(NOPAYLOAD)

install: all $(CMDS)

clean:
	-$(RM) $(CLEANFILES)

clobber: clean
	-$(RM) $(CLOBBERFILES)

$(CMDS): $(TESTDIR) $(PROG) $(BHYVE_PROG) $(NOPAYLOAD)

$(TESTDIR):
	$(INS.dir)

$(TESTDIR)/%: %
	$(INS.file)

$(TESTDIR)/%: %.ksh
	$(INS.rename)

payload_%.o: payload_%.S
	$(COMPILE.s) -o $@ $<

payload_start.o: payload_start.S
	$(COMPILE.s) -o $@ $<

payload_%: payload_start.o payload_%.o
	$(LD) -dn -e _start -M Mapfile.payload -o $@ $^

pobj_%.s: payload_%
	@echo " .data"                                  > $@
	@echo " .globl payload_data"                    >> $@
	@echo "payload_data:"                           >> $@
	$(ELFEXTRACT) $^                                >> $@
	@echo " .size  payload_data, [.-payload_data]"  >> $@
	@echo " .align 4"                               >> $@
	@echo " .globl payload_size"                    >> $@
	@echo " .size payload_size, 4"                  >> $@
	@echo "payload_size:"                           >> $@
	@echo " .data"                                  >> $@
	@echo " .long  [.-payload_data]"                >> $@

pobj_%.o: pobj_%.s
	$(COMPILE.s) -o $@ $^
	$(POST_PROCESS)

bar_relocate: bar_relocate.c pobj_bar_relocate.o
	$(LINK.c) -o $@ bar_relocate.c pobj_bar_relocate.o $(LDLIBS)
	$(POST_PROCESS)

bootrom_fdt: bootrom_fdt.c pobj_bootrom_fdt.o
	$(LINK.c) -o $@ bootrom_fdt.c pobj_bootrom_fdt.o $(LDLIBS)
	$(POST_PROCESS)

viona_ring_order: viona_ring_order.c
	$(LINK.c) -o $@ viona_ring_order.c $(LDLIBS)
	$(POST_PROCESS)

viona_zone: viona_zone.c
	$(LINK.c) -o $@ viona_zone.c $(LDLIBS)
	$(POST_PROCESS)

%: %.c pobj_%.o $(COMMON_OBJS)
	$(LINK.c) -o $@ $^ $(LDLIBS)
	$(POST_PROCESS)
