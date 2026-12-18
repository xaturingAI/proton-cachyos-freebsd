#!/bin/sh
# bsd-gamemode.sh: a tiny FreeBSD stand-in for Linux's Feral "gamemode".
# Run as root:  bsd-gamemode.sh on   (before playing)
#               bsd-gamemode.sh off  (after; restores the saved values)
#               bsd-gamemode.sh status
#
# What "on" changes, and why:
#  - dev.hwpstate_intel.N.epp=0: Intel Speed Shift energy/performance hint.
#    50 (default) = balanced: the CPU ramps up late and drops clocks between
#    frames.  0 = ramp to full turbo immediately.  Biggest win on laptops.
#  - kern.timecounter.alloweddeviation=0: the kernel may otherwise delay a
#    timer wakeup by up to 5% of its length to batch interrupts.  Games pace
#    frames with short sleeps (Sleep(1), ntsync timeouts), so 0 = on-time.
#  - powerd stopped: with Speed Shift the hardware picks clocks itself; powerd
#    only fights it.
# Nothing here is permanent; "off" puts every value back.
set -eu
STATE=/var/run/bsd-gamemode.state

ncpu=$(sysctl -n hw.ncpu)

save_and_set() {	# $1 = sysctl name, $2 = new value
	if old=$(sysctl -n "$1" 2>/dev/null); then
		echo "$1=$old" >> "$STATE"
		sysctl "$1=$2" >/dev/null
	fi
}

case "${1:-status}" in
on)
	[ -e "$STATE" ] && { echo "already on (state in $STATE)"; exit 0; }
	: > "$STATE"
	i=0
	while [ $i -lt "$ncpu" ]; do
		save_and_set "dev.hwpstate_intel.$i.epp" 0
		i=$((i + 1))
	done
	save_and_set kern.timecounter.alloweddeviation 0
	if service powerd status >/dev/null 2>&1; then
		service powerd stop >/dev/null && echo "powerd=running" >> "$STATE"
	fi
	echo "game mode on"
	;;
off)
	[ -e "$STATE" ] || { echo "not on"; exit 0; }
	while IFS= read -r line; do
		case "$line" in
		powerd=running) service powerd start >/dev/null ;;
		*) sysctl "$line" >/dev/null ;;
		esac
	done < "$STATE"
	rm -f "$STATE"
	echo "game mode off (values restored)"
	;;
status)
	[ -e "$STATE" ] && echo "game mode: on" || echo "game mode: off"
	sysctl dev.hwpstate_intel.0.epp kern.timecounter.alloweddeviation 2>/dev/null
	sysctl dev.cpu | grep temperature | sort
	;;
*)
	echo "usage: $0 on|off|status" >&2
	exit 1
	;;
esac
