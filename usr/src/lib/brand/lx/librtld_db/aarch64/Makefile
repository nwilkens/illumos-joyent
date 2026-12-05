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

COBJS64 =	lx_librtld_db64.o

include ../Makefile.com
include $(SRC)/lib/Makefile.lib.64

# There are no 32-bit processes, and librtld_db has no 32-bit support.
COBJS =

CLOBBERFILES = $(ROOTLIBDIR)/$(DYNLIB)

install: all $(ROOTLIBS)
