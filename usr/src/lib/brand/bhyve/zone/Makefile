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
# Copyright 2020 Joyent, Inc.
# Copyright 2026 Edgecast Cloud LLC.
#

include $(SRC)/cmd/Makefile.cmd
include ../Makefile.bhyve
include $(SRC)/cmd/Makefile.cmd.64

PROGS =		attach binstall detach statechange uninstall

PROG1 =		boot
PROG2 =		bhhwcompat
PROGS +=	$(PROG1) $(PROG2)
CLEANFILES +=	$(PROG1) $(PROG2)

$(PROG1) :=	LDLIBS += -lnvpair -lcustr
BHHW_CPPFLAGS_amd64 = -I$(COMPAT)/bhyve -I$(CONTRIB)/bhyve \
	$(CPPFLAGS.master) -I$(SRC)/uts/intel \
	-I$(COMPAT)/bhyve/amd64 -I$(CONTRIB)/bhyve/amd64
BHHW_CPPFLAGS_aarch64 = $(CPPFLAGS.master)
$(PROG2) :=	CPPFLAGS = $(BHHW_CPPFLAGS_$(MACH64))

BOOT_OBJS =	boot.o $(BOOT_OBJS_$(MACH64))
BOOT_OBJS_aarch64 = boot_aarch64.o
CLEANFILES +=	boot.o boot_aarch64.o

TEMPLATES =	SYSbhyve.xml
XMLDOCS =	config.xml platform.xml
CLOBBERFILES =	$(ROOTXMLDOCS) $(ROOTTEMPLATES) $(ROOTPROGS)

# This shouldn't be necessary, but for some reason the same thing in
# ../../Makefile.brand is not being picked up.
$(ROOTPROGS) :=	FILEMODE = 755

all: $(PROGS)

$(PROG1): $(BOOT_OBJS)
	$(LINK.c) -o $@ $(BOOT_OBJS) $(LDLIBS)
	$(POST_PROCESS)

# arm64 has its own template: the x86 one names an x86 bootrom.
TEMPLATE_DIR_aarch64 = aarch64/
TEMPLATE_SRC =	$(TEMPLATE_DIR_$(MACH64))SYSbhyve.xml
$(ROOTTEMPLATEDIR)/SYSbhyve.xml: $(TEMPLATE_SRC)
	$(RM) $@; $(INS) -s -m $(FILEMODE) -f $(@D) $(TEMPLATE_SRC)

install: $(PROGS) $(ROOTPROGS) $(ROOTXMLDOCS) $(ROOTTEMPLATES)

clean:
	$(RM) $(CLEANFILES)

include $(SRC)/cmd/Makefile.targ
