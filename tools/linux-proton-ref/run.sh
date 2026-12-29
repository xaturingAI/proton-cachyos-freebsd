#!/bin/sh
# Version 66 reference run (PLAN 111): start an EAC game with Valve's own
# LINUX Proton 11.0 inside linux-steam-utils' Steam Runtime 4 chroot
# (Proton 11's toolmanifest requires tool 4183110 = SteamLinuxRuntime_4;
# its wineserver needs GLIBC_2.38, which sniper's 2.31 lacks),
# under the Linuxulator, the way Linux Steam runs it (without pressure-vessel).
#
# Why: on our native Proton, EAC's in-game client never answers EOS
# (GetProcAddress(0xE08)). Here the same EAC Linux module runs in a Linux
# Wine and the game uses Valve's real steamclient.so through the running
# Steam client. Then tools/eac-probe/eac_probe.py (reads /compat/linux/proc)
# shows whether EAC hooks kernel32/EOS on this machine.
#
# Needs: Steam (linux-steam-utils) running and signed in, so its launcher
# service and steamclient are up. Not root.
#
# Uses its own prefix under ~/src/linux-proton-ref/compatdata/<appid>: the
# game's real prefix and saves are never touched (a fresh character/save
# there is expected).
#
#   tools/linux-proton-ref/run.sh [appid]      (default 2622380 NIGHTREIGN)
#   1245620 ELDEN RING, 553850 HELLDIVERS 2
#
# MAP_FIXED_NOREPLACE: until kmod/kernel-patches/patch-linux-mmap-fixed-noreplace.diff
# is booted, the run preloads noreplace-preload.c (built here with clang, one
# .so per arch, picked by glibc's $LIB), which gives the flag its Linux meaning
# in userland. Without it Wine cannot start wineserver (PLAN 114). It never
# acts once the kernel answers correctly. LINUX_REF_NO_PRELOAD=1 turns it off.
#
# Three more FreeBSD Linuxulator gaps, handled here (PLAN 115):
#  - kern.elf64.pie_base: linux64 has no SV_ASLR, so every Linux 64-bit PIE
#    loads at pie_base (stock 0x01021000). Wine's static-PIE wine64-preloader
#    then reserves 0x110000-0x68000000 over its own code and dies (SIGBUS).
#    Linux loads PIEs at 0x555555554000; the owner sets that (root, no
#    reboot, not kept across reboots):
#        sudo sysctl kern.elf64.pie_base=0x555555554000
#    Undo: sudo sysctl kern.elf64.pie_base=16912384
#  - ulimit -d 16384: FreeBSD's mmap(0) only searches above brk + data limit
#    (compat.linux32.maxdsiz, 512 MB = 0x9d405000 for 32-bit wine), all of
#    which Wine reserves, so posix_spawn of wineserver gets ENOMEM. Linux
#    would use the free space below. A 16 MB data limit puts the floor below
#    Wine's 0x7f000000 reservation (glibc malloc falls back to mmap).
#  - PROTON_NO_NTSYNC=1: our ntsync.ko answers only FreeBSD-encoded ioctls;
#    the Linux wineserver's NTSYNC_IOC_CREATE_EVENT (0x40084e87) gets EINVAL
#    ("wineserver: out of memory"). Server-side sync is used instead.
#
# Logs: ~/src/linux-proton-ref/steam-<appid>.log (PROTON_LOG=1) and
# ~/src/linux-proton-ref/run-<appid>.log (this script and Proton's stderr).
set -eu

appid=${1:-2622380}
case $appid in
2622380) dir="ELDEN RING NIGHTREIGN"; exe="Game/start_protected_game.exe"; args="" ;;
1245620) dir="ELDEN RING"; exe="Game/start_protected_game.exe"; args="" ;;
553850) dir="Helldivers 2"; exe="start_protected_game.exe"; args="--bundle-dir data --release" ;;
*) echo "unknown appid $appid (2622380, 1245620, 553850)" >&2; exit 2 ;;
esac

steam_root=$HOME/.steam/steam
library=/mnt/tank/SteamLibrary
game=$library/steamapps/common/$dir
proton="$steam_root/steamapps/common/Proton 11.0"
runtime=
for lib in "$library" "$steam_root"; do
	[ -d "$lib/steamapps/common/SteamLinuxRuntime_4" ] && { runtime=$lib/steamapps/common/SteamLinuxRuntime_4; break; }
done
[ -n "$runtime" ] || { echo "missing: SteamLinuxRuntime_4 (install it in Steam: tool 4183110)" >&2; exit 1; }
# lsu-mount-runtime builds the chroot here (LSU_TMPDIR_PATH/<runtime dir name>).
mroot=$HOME/.steam/tmp/$(basename "$runtime")
out=$HOME/src/linux-proton-ref
compat=$out/compatdata/$appid

for p in "$game/$exe" "$proton/proton" "$runtime" "$steam_root/steamapps/common/Proton EasyAntiCheat Runtime"; do
	[ -e "$p" ] || { echo "missing: $p" >&2; exit 1; }
done
if [ "$(sysctl -n kern.elf64.pie_base)" -lt 4294967296 ]; then
	echo "kern.elf64.pie_base is $(sysctl -n kern.elf64.pie_base): Wine's 64-bit preloader would map over itself." >&2
	echo "Run (root, no reboot): sudo sysctl kern.elf64.pie_base=0x555555554000" >&2
	exit 1
fi
if ! pgrep -f 'lsu-launcher-service' >/dev/null; then
	echo "Steam (linux-steam-utils) is not running: start Steam and sign in first." >&2
	exit 1
fi
mkdir -p "$compat" "$out"

# Build the NOREPLACE preload (x86_64 and i386) when the source is newer.
preload=
if [ "${LINUX_REF_NO_PRELOAD:-0}" != 1 ]; then
	src=$(dirname "$0")/noreplace-preload.c
	for a in x86_64:x86_64-linux-gnu i686:i386-linux-gnu; do
		so=$out/noreplace/lib/${a#*:}/libnoreplace.so
		[ "$so" -nt "$src" ] && continue
		mkdir -p "$(dirname "$so")"
		clang --target="${a%%:*}-linux-gnu" -O2 -fPIC -shared -nostdlib \
			-ffreestanding -fno-stack-protector -fuse-ld=lld \
			-Wl,--hash-style=both -Wall -Wextra -Werror -o "$so" "$src"
	done
	# Literal $LIB: glibc's ld.so expands it per process (64- or 32-bit).
	# shellcheck disable=SC2016
	preload=$out/noreplace/'$LIB'/libnoreplace.so
fi
# NVIDIA's Linux driver needs dummy-uvm.so (fake /dev/nvidia-uvm) under the
# Linuxulator, the same rule as ~/.local/bin/steam-launch. Steam adds it to
# the games it starts (LSU_EXTRA_PRELOAD); this script must add it itself,
# or vkd3d-proton fails "Failed to create Vulkan device, vr -3" and the game
# crashes right after EAC's 301 (2026-12-27 22:04). Path inside the chroot.
if [ "${LINUX_REF_NO_UVM:-0}" != 1 ] && [ -n "$(sysctl -nq hw.nvidia.version 2>/dev/null)" ]; then	# LINUX_REF_NO_UVM=1: off
	export LSU_EXTRA_PRELOAD=dummy-uvm.so
	preload=${preload:+$preload:}/usr/steam-utils/lib64/dummy-uvm.so
fi
log=$out/run-$appid.log
echo "linux-proton-ref: appid $appid, $(cat "$proton/version"), prefix $compat" | tee "$log"

# What Steam sets for a compat-tool launch (Proton 11 reads these).
export SteamAppId=$appid SteamGameId=$appid STEAM_COMPAT_APP_ID=$appid
export STEAM_COMPAT_DATA_PATH=$compat
export STEAM_COMPAT_CLIENT_INSTALL_PATH=$steam_root
# The library is mounted whole into the chroot (STEAM_COMPAT_MOUNTS): Proton's
# game drive needs steamapps' parent writable and on the same filesystem
# (proton get_validated_steamapps_parent), which separate nullfs mounts of
# steamapps or the game folder would break. Proton gets the library and
# install paths only inside the chroot (below), so lsu-mount-runtime does
# not mount them again on their own.
export STEAM_COMPAT_MOUNTS=$library
unset STEAM_COMPAT_INSTALL_PATH STEAM_COMPAT_LIBRARY_PATHS 2>/dev/null || true
export STEAM_COMPAT_TOOL_PATHS="$proton"
export PROTON_EAC_RUNTIME="$steam_root/steamapps/common/Proton EasyAntiCheat Runtime"
export SteamClientLaunch=1 SteamEnv=1 SteamOverlayGameId=$appid
export PROTON_LOG=${LINUX_REF_LOG:-1} PROTON_LOG_DIR=$out	# LINUX_REF_LOG=+server etc. adds channels
export PROTON_NO_NTSYNC=1	# see the header: Linux ntsync ioctls are not translated
# Keep our FreeBSD Proton's variables out of this Linux run.
unset WINEPREFIX WINEDEBUG WINEDLLOVERRIDES LD_PRELOAD HEARTH_STEAMCLIENT_SESSION \
	HEARTH_STEAMCLIENT_LOG HEARTH_STEAMCLIENT_LINK 2>/dev/null || true

cd "$(dirname "$game/$exe")"
# lsu-run-in-chroot mounts STEAM_COMPAT_MOUNTS only when it builds the chroot.
# If something else built it first (a kernel test run with lsu-run-in-chroot,
# 2026-12-28), it says "already set up" and the library is missing inside:
# "can't cd to .../Game". Mount the library ourselves in that case
# (vfs.usermount; the unmount loop at the end removes it with the rest).
if [ -d "$mroot/usr" ] && ! mount -p | awk -v m="$mroot$library" '$2 == m { f = 1 } END { exit !f }'; then
	mkdir -p "$mroot$library"
	mount -t nullfs "$library" "$mroot$library" && echo "mounted $library into the existing chroot" | tee -a "$log"
fi
# shellcheck disable=SC2086
/opt/steam-utils/bin/lsu-run-in-chroot "$runtime" \
	/bin/sh -c '
		ulimit -d 16384
		# Wine rebuilds the environment for processes started from Windows
		# code (the game), so LD_PRELOAD never reaches them and NVIDIA
		# Vulkan had no dummy-uvm.so (vkCreateDevice -3, 2026-12-27 22:15).
		# glibc reads /etc/ld.so.preload in every process, whatever the
		# environment: put it there when the chroot /etc is writable.
		if [ -n "$LSU_EXTRA_PRELOAD" ]; then
			if echo "/usr/steam-utils/lib64/$LSU_EXTRA_PRELOAD" >/etc/ld.so.preload 2>/dev/null; then
				echo "ld.so.preload: /usr/steam-utils/lib64/$LSU_EXTRA_PRELOAD"
			else
				echo "ld.so.preload: /etc not writable, game gets no $LSU_EXTRA_PRELOAD"
			fi
		fi
		exec "$@"' sh \
	/usr/bin/env STEAM_COMPAT_INSTALL_PATH="$game" STEAM_COMPAT_LIBRARY_PATHS="$library/steamapps" \
	${preload:+LD_PRELOAD="$preload"} \
	/usr/bin/python3 "$proton/proton" waitforexitandrun "$game/$exe" $args >>"$log" 2>&1 &
pid=$!
echo "started (pid $pid). At the game's main menu, in another terminal:" | tee -a "$log"
echo "  sudo python3 $(dirname "$0")/../eac-probe/eac_probe.py --out $out/probe-linuxproton-$appid.txt" | tee -a "$log"
echo "Then quit the game normally. Logs: $log, $out/steam-$appid.log" | tee -a "$log"
rc=0
wait $pid || rc=$?
echo "exit: $rc" >>"$log"
# Proton's wineserver and services linger a few seconds after the game;
# unmounting under them fails ("left mounted"). Wait up to 60 s for them.
for _ in $(seq 1 60); do
	pgrep -f "$proton/files" >/dev/null || break
	sleep 1
done
# Wine processes started inside this chroot (start_protected_game, Wine's
# steam.exe, svchost, xalia) can ignore SIGTERM and keep running after
# Proton returns; they then hold the mounts and the next run starts on top
# of them (2026-12-27 21:47). Kill whatever still has files open under this
# run's chroot. fstat only sees our own processes, and Steam's own runtime
# lives in a different directory, so the Steam client is never touched.
fstat -f "$mroot" 2>/dev/null | awk 'NR > 1 { print $3 }' | sort -u |
while read -r p; do
	kill -9 "$p" 2>/dev/null && echo "killed leftover pid $p" >>"$log"
done
sleep 2
# Unmount ONLY this run's chroot. Never call lsu-umount here: it unmounts every
# mount of this user under ~/.steam/tmp, including the runtime the running
# Steam client lives in, which killed Steam (and with it plasmashell's Steam
# tray entry) on 2026-12-27 11:42.
mount -p | awk -v r="$mroot" '$2 == r || index($2, r "/") == 1 { print $2 }' | sort -r |
while read -r m; do
	m=$(printf '%b' "$m")	# mount -p writes spaces as \040
	umount "$m" 2>/dev/null || echo "left mounted: $m" >>"$log"
done
