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
# Copyright 2013 Pluribus Networks Inc.
# Copyright 2026 Edgecast Cloud LLC.
#

#
# The arm64 library is built from the sources in this directory alone; the
# x86 library in ../common does not apply.
#

LIBRARY		= libvmmapi.a
VERS		= .1
OBJECTS		= vmmapi.o expand_number.o

include ../../Makefile.lib
include ../../Makefile.rootfs
include ../../Makefile.lib.64

SRCDIR		= .
LIBS		= $(DYNLIB)
CPPFLAGS	+= -I$(SRC)/uts/aarch64 -I$(COMPAT)/bhyve -I$(COMPAT)/bhyve/aarch64
LDLIBS		+= -lc

.KEEP_STATE:

all: $(LIBS)

install: all $(ROOTLIBS) $(ROOTLINKS)

pics/%.o: $(CONTRIB)/bhyve/lib/libutil/%.c
	$(COMPILE.c) -o $@ $<
	$(POST_PROCESS_O)

include ../../Makefile.targ
