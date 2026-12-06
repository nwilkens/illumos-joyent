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
# Check how the bhyve brand's boot program turns the zone's bootrom attribute
# into bhyve's bootrom option on arm64: "uefi" and no value name edk2, "uboot"
# names U-Boot, other absolute paths pass through without a check in the
# global zone, and relative paths and paths with ".." are refused.
#
# The boot program writes bhyve's arguments under the zone path it is given,
# so this gives it a scratch zone path.  It also marks the named zone for
# restart on init exit, as every boot of that zone does, which the zone only
# allows in the ready state.
#
# Usage: brand_bootrom zone	(BOOT in the environment: another boot program)
#
# The zone must be a bhyve zone in the ready state (zoneadm ready).
#

BOOT=${BOOT:-/usr/lib/brand/bhyve/boot}
UEFI=/usr/share/bhyve/uefi-rom.bin
UBOOT=/usr/share/bhyve/uboot-rom.bin
zone=$1
failures=0

if [[ -z $zone ]]; then
	print -u2 "usage: brand_bootrom zone"
	exit 2
fi
zp=$(mktemp -d /var/tmp/brand_bootrom.XXXXXX) || exit 1
trap 'rm -rf "$zp"' EXIT

fail() {
	print "FAIL brand_bootrom: $*"
	(( failures++ ))
}

# Run the boot program with bootrom set to $1 ("-" for no value).  On
# success print the bootrom option it gave bhyve, else "status N: " and its
# error.
run() {
	typeset out rc

	rm -rf "$zp/root" && mkdir -p "$zp/root/var/run" || exit 1
	out=$(
		unset _ZONECFG_attr_bootrom
		[[ $1 != - ]] && export _ZONECFG_attr_bootrom="$1"
		_ZONECFG_attr_com1=/dev/null "$BOOT" "$zone" "$zp"
	)
	rc=$?
	if (( rc != 0 )); then
		print -- "status $rc: $out"
		return
	fi
	# The packed nvlist puts each string's length just before it.
	strings "$zp/root/var/run/bhyve/zhyve.cmd" |
	    sed -n 's/^.*\(bootrom=\)/\1/p'
}

# want attr-value expected-output
want() {
	typeset got

	got=$(run "$1")
	[[ $got == "$2" ]] || fail "bootrom '$1': got '$got', want '$2'"
}

# refused attr-value expected-error-text
refused() {
	typeset got

	got=$(run "$1")
	[[ $got == "status "[1-9]*": Error: attr bootrom: "*"$2"* ]] ||
	    fail "bootrom '$1': got '$got', want an error with '$2'"
}

notpath="is not 'uefi', 'uboot' or an absolute path without '..'"

want - "bootrom=$UEFI"
want uefi "bootrom=$UEFI"
want uboot "bootrom=$UBOOT"
want "$UEFI" "bootrom=$UEFI"
# Neither exists in the global zone; bhyve opens them in the zone.
want /usr/nonexistent/rom.bin "bootrom=/usr/nonexistent/rom.bin"
want /vm/rom.bin "bootrom=/vm/rom.bin"
want /vm/..rom.bin "bootrom=/vm/..rom.bin"
want /vm/./rom.bin "bootrom=/vm/./rom.bin"

refused bios "x86 only"
refused rom.bin "$notpath"
refused ../rom.bin "$notpath"
refused /usr/../etc/shadow "$notpath"
refused /usr/share/bhyve/../../../etc/shadow "$notpath"
refused /vm//..//rom.bin "$notpath"
refused /vm/.. "$notpath"
refused "" "$notpath"

if (( failures != 0 )); then
	exit 1
fi
print "PASS brand_bootrom"
exit 0
