#!/bin/ksh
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
# Check that the bhyve brand's boot program gives arm64 VMs modern virtio
# devices unless the zone's virtio1 attribute is "false".
#
# Usage: brand_virtio zone	(BOOT in the environment: another boot program)
#
# The zone must be a bhyve zone in the ready state (zoneadm ready); see
# brand_bootrom.
#

BOOT=${BOOT:-/usr/lib/brand/bhyve/boot}
zone=$1
failures=0

if [[ -z $zone ]]; then
	print -u2 "usage: brand_virtio zone"
	exit 2
fi
zp=$(mktemp -d /var/tmp/brand_virtio.XXXXXX) || exit 1
trap 'rm -rf "$zp"' EXIT

# want attr-value ("-" for none) expected-option
want() {
	typeset got rc

	rm -rf "$zp/root" && mkdir -p "$zp/root/var/run" || exit 1
	got=$(
		unset _ZONECFG_attr_virtio1
		[[ $1 != - ]] && export _ZONECFG_attr_virtio1="$1"
		_ZONECFG_attr_com1=/dev/null "$BOOT" "$zone" "$zp"
	)
	rc=$?
	if (( rc == 0 )); then
		got=$(strings "$zp/root/var/run/bhyve/zhyve.cmd" |
		    sed -n 's/^.*\(virtio\.modern=\)/\1/p')
	else
		got="status $rc: $got"
	fi
	if [[ $got != "$2" ]]; then
		print "FAIL brand_virtio: virtio1 '$1': got '$got', want '$2'"
		(( failures++ ))
	fi
}

want - virtio.modern=true
want true virtio.modern=true
want yes virtio.modern=true
want false virtio.modern=false

if (( failures != 0 )); then
	exit 1
fi
print "PASS brand_virtio"
exit 0
