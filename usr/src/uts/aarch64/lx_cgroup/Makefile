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
# Copyright 2019 Joyent, Inc.
# Copyright 2026 Edgecast Cloud LLC.
#

UTSBASE	= ../..

LX_CMN		= $(SRC)/common/brand/lx

MODULE		= lx_cgroup
OBJECTS		= $(LX_CGROUP_OBJS:%=$(OBJS_DIR)/%)
ROOTMODULE	= $(USR_FS_DIR)/$(MODULE)

INC_PATH	+= -I$(UTSBASE)/common/brand/lx -I$(LX_CMN)

include $(UTSBASE)/aarch64/Makefile.aarch64

ALL_TARGET	= $(BINARY)
INSTALL_TARGET	= $(BINARY) $(ROOTMODULE)

CFLAGS		+= $(CCVERBOSE)

LDFLAGS		+= -Nbrand/lx_brand

# needs work
$(OBJS_DIR)/cgrps_vnops.o := SMOFF += signed

.KEEP_STATE:

def:		$(DEF_DEPS)

all:		$(ALL_DEPS)

clean:		$(CLEAN_DEPS)

clobber:	$(CLOBBER_DEPS)

install:	$(INSTALL_DEPS)

include $(UTSBASE)/aarch64/Makefile.targ

include $(UTSBASE)/aarch64/lx_cgroup/Makefile.rules
