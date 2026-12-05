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
ISAOBJS=	lx_sigframe.o

ASFLAGS	+= -P -D_ASM

include ../Makefile.com
include $(SRC)/lib/Makefile.lib.64

DYNFLAGS +=	-Wl,-I/native/lib/ld.so.1

POFILE=		lx_brand.po
MSGFILES=	$(CSRCS)

ASSYMDEP_OBJS = lx_handler.o

install: all $(ROOTLIBS)

$(POFILE): $(MSGFILES)
	$(BUILDPO.msgfiles)

_msg: $(MSGDOMAINPOFILE)

include $(SRC)/Makefile.msg.targ
