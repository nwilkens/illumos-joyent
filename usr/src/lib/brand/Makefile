#
# CDDL HEADER START
#
# The contents of this file are subject to the terms of the
# Common Development and Distribution License (the "License").
# You may not use this file except in compliance with the License.
#
# You can obtain a copy of the license at usr/src/OPENSOLARIS.LICENSE
# or http://www.opensolaris.org/os/licensing.
# See the License for the specific language governing permissions
# and limitations under the License.
#
# When distributing Covered Code, include this CDDL HEADER in each
# file and include the License file at usr/src/OPENSOLARIS.LICENSE.
# If applicable, add the following below this CDDL HEADER, with the
# fields enclosed by brackets "[]" replaced with your own identifying
# information: Portions Copyright [yyyy] [name of copyright owner]
#
# CDDL HEADER END
#
#
# Copyright (c) 2006, 2010, Oracle and/or its affiliates. All rights reserved.
# Copyright 2019 Joyent, Inc.
# Copyright 2025 MNX Cloud, Inc.
# Copyright 2026 Edgecast Cloud LLC.
#

include $(SRC)/Makefile.master

.PARALLEL:


# XXXARM: Actual brand support not yet ported (and only sn1 practical)
aarch64_SUBDIRS = bhyve
i386_SUBDIRS = bhyve kvm lx solaris10 labeled sn1
sparc_SUBDIRS = solaris10 labeled sn1
aarch64_SUBDIRS = lx

SUBDIRS =	\
	shared	\
	.WAIT	\
	ipkg	\
	jcommon	\
	joyent	\
	joyent-minimal	\
	builder	\
	$($(MACH)_SUBDIRS)

i386_MSGSUBDIRS = lx solaris10
sparc_MSGSUBDIRS = solaris10
aarch64_MSGSUBDIRS = lx

MSGSUBDIRS =	\
	shared	\
	$($(MACH)_MSGSUBDIRS)

all :=		TARGET= all
install :=	TARGET= install
clean :=	TARGET= clean
clobber :=	TARGET= clobber
_msg :=		TARGET= _msg

.KEEP_STATE:

all install clean clobber: $(SUBDIRS)


_msg: $(MSGSUBDIRS)

$(SUBDIRS): FRC
	@cd $@; pwd; $(MAKE) $(TARGET)

FRC:
