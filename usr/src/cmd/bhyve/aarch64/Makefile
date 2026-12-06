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

LIBFDT_OBJS = \
	fdt.o			\
	fdt_ro.o		\
	fdt_rw.o		\
	fdt_strerror.o		\
	fdt_sw.o		\
	fdt_wip.o

BHYVE_OBJS = $(COMMON_OBJS)	\
	bhyverun_machdep.o	\
	fdt.o			\
	pci_irq.o		\
	vmexit.o		\
	$(LIBFDT_OBJS:%=libfdt/%)

include ../Makefile.com

#
# The aarch64 directory is deliberately not on the include path: its fdt.h
# would hide the libfdt header of the same name.
#
CPPFLAGS += -I$(SRC)/contrib/libfdt
# sys/viona_io.h is in uts/intel/sys; it is searched last.
pics/pci_virtio_viona.o := CPPFLAGS += -I$(SRC)/uts/intel

pics/libfdt/%.o := SMOFF = all

install: all $(ROOTUSRSBINPROG)

pics/pci_irq.o: pci_irq.c
	$(COMPILE.c) pci_irq.c -o $@
	$(POST_PROCESS_O)

pics/libfdt/%.o: $(SRC)/contrib/libfdt/%.c
	$(MKDIR) -p pics/libfdt
	$(COMPILE.c) $< -o $@
	$(POST_PROCESS_O)
