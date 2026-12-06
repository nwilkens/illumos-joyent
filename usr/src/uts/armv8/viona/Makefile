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

#
# viona for arm64 guests, built from the x86 sources in uts/intel/io/viona.
#

UTSBASE	= ../..

MODULE		= viona
VIONA_OBJS	= viona_main.o viona_ring.o viona_rx.o viona_tx.o viona_hook.o
OBJECTS		= $(VIONA_OBJS:%=$(OBJS_DIR)/%)
ROOTMODULE	= $(USR_DRV_DIR)/$(MODULE)
CONF_SRCDIR	= $(UTSBASE)/intel/io/viona
MAPFILE		= $(UTSBASE)/intel/io/viona/viona.mapfile

include $(UTSBASE)/armv8/Makefile.armv8

ALL_TARGET	= $(BINARY) $(SRC_CONFILE)
INSTALL_TARGET	= $(BINARY) $(ROOTMODULE) $(ROOT_CONFFILE)

# sys/viona_io.h and sys/vmm_drv.h are in uts/intel/sys; it is searched last.
INC_PATH	+= -I$(UTSBASE)/intel

CFLAGS		+= $(CCVERBOSE)
LDFLAGS		+= -N drv/dld -N misc/mac -N misc/dls -N drv/vmm -N misc/neti
LDFLAGS		+= -N misc/hook
LDFLAGS		+= -M $(MAPFILE)

.KEEP_STATE:

def:		$(DEF_DEPS)

all:		$(ALL_DEPS)

clean:		$(CLEAN_DEPS)

clobber:	$(CLOBBER_DEPS)

install:	$(INSTALL_DEPS)

include $(UTSBASE)/armv8/Makefile.targ

$(OBJS_DIR)/%.o:	$(UTSBASE)/intel/io/viona/%.c
	$(COMPILE.c) -o $@ $<
	$(CTFCONVERT_O)
