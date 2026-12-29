#!/bin/sh
# Capture what EAC's in-game module sees on a real Linux system, as the
# reference for the FreeBSD port (PLAN 138).  Run on Linux while the game is
# up (main menu, after an online try).  Read-only: no strace/gdb/ptrace on
# the game (EAC checks for a tracer), only /proc reads and file copies.
#
#   sh capture.sh [appid] [exe-name]       default: 2622380 nightreign.exe
#
# Output: ~/eac-linux-ref-<appid>-<date>/ and a .tar.gz of it.
set -u
appid=${1:-2622380}
exe=${2:-nightreign.exe}
out="$HOME/eac-linux-ref-$appid-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$out" || exit 1
log() { echo "$*" | tee -a "$out/capture.log"; }

# Steam library holding the game's prefix
steam="$HOME/.steam/steam"
[ -d "$steam" ] || steam="$HOME/.local/share/Steam"
libs=$(sed -n 's/^[[:space:]]*"path"[[:space:]]*"\(.*\)"/\1/p' "$steam/steamapps/libraryfolders.vdf" 2>/dev/null)
pfx=
for l in $libs "$steam"; do
	[ -d "$l/steamapps/compatdata/$appid/pfx" ] && { pfx="$l/steamapps/compatdata/$appid/pfx"; break; }
done
log "appid $appid exe $exe prefix ${pfx:-not found}"

# 1. system identity (what EAC may compare)
{ uname -a; cat /etc/os-release; echo; cat /proc/version; } > "$out/system.txt" 2>&1
ls -la /dev/shm > "$out/dev-shm.txt" 2>&1
mount > "$out/mounts.txt" 2>&1

# 2. the game process and its parents
pid=$(pgrep -f "$exe" | grep -v -x "$$" | head -1)   # not this script (its args hold the name)
if [ -z "$pid" ]; then
	log "no running $exe: start the game first (leave it at the main menu)"
else
	log "game pid $pid"
	g="$out/game"
	mkdir -p "$g"
	for f in maps status cmdline comm mountinfo cgroup limits stat personality; do
		cat "/proc/$pid/$f" > "$g/$f" 2>&1
	done
	tr '\0' '\n' < "/proc/$pid/cmdline" > "$g/cmdline.txt"
	tr '\0' '\n' < "/proc/$pid/environ" | sed 's/=.*//' | sort > "$g/environ-names.txt"   # names only
	for fd in /proc/$pid/fd/*; do printf '%s -> %s\n' "${fd##*/}" "$(readlink "$fd")"; done > "$g/fd-links.txt" 2>&1
	for t in /proc/$pid/task/*; do printf '%s %s\n' "${t##*/}" "$(cat "$t/comm")"; done > "$g/threads.txt" 2>&1
	grep -i -E 'memfd|eac|easyanti|eossdk|\(deleted\)|/dev/shm' "$g/maps" > "$g/maps-eac.txt"
	# parent chain (bootstrapper, wine, reaper, steam)
	p=$pid; n=0
	while [ "$p" -gt 1 ] && [ $n -lt 8 ]; do
		pp=$(awk '/^PPid:/ {print $2}' "/proc/$p/status")
		printf '%s %s %s\n' "$p" "$(cat /proc/$p/comm)" "$(tr '\0' ' ' < /proc/$p/cmdline | cut -c1-200)" >> "$out/parents.txt"
		p=$pp; n=$((n + 1))
	done
fi

# 3. EAC and EOS logs from the prefix
if [ -n "$pfx" ]; then
	find "$pfx/drive_c/users" \( -iname 'anticheatlauncher.log' -o -iname '*.log' -path '*EasyAntiCheat*' \) \
		-exec cp --parents {} "$out/" \; 2>/dev/null
	find "$pfx/drive_c/users" -ipath '*EpicGames*' -iname '*.log' -mmin -120 -exec cp --parents {} "$out/" \; 2>/dev/null
fi

# 4. the Proton log of this run (PROTON_LOG=1 in the launch options)
for f in "$HOME"/steam-"$appid"*.log; do
	[ -f "$f" ] && { cp "$f" "$out/"; log "proton log: $f"; }
done

tar -czf "$out.tar.gz" -C "$(dirname "$out")" "$(basename "$out")" && log "archive: $out.tar.gz"
