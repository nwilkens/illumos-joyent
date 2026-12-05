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

ISASRCDIR=.
TARGET_ARCH=$(MACH64)

include ../Makefile.com
include $(SRC)/lib/Makefile.lib.64

MAPFILES =	mapfile-vers
SONAME =	linux-vdso.so.1

SAVEARGS =

#
# The entry point is the signal return trampoline, so that the brand library
# can find it from the ELF header of the mapped vDSO.
#
BUILD.SO =	$(LD) -o $@ $(GSHARED) -e __kernel_rt_sigreturn $(DYNFLAGS) \
		$(PICS) $(LDLIBS)

CLOBBERFILES	= $(ROOTLIBDIR)/$(DYNLIB)

install: all $(ROOTLIBS)
