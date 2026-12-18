#!/bin/sh
# Merge the proton-cachyos release tarball into the staged native build.
#   $1 = extracted release dir, $2 = staged tool dir (<STAGEDIR>/<PREFIX>/proton-cachyos)
#
# Rules:
#  - Files the native wine-cachyos build already installed are never replaced.
#  - Linux ELF objects are skipped (bundled glibc libs, i386-unix/x86_64-unix,
#    nvidia-libs .dll.so, protonfixes helper binaries, wine-preloader).
#  - Exceptions, Linux unixlibs that FreeBSD Wine loads through libc6-shim
#    (exactly as games/linux-steam-utils does for emulators/wine-proton):
#    x86_64-unix/lsteamclient.so (Steam client bridge) and
#    nvidia-libs/nvml/wine/x86_64-unix/nvml.so (wine-nvml; it dlopens
#    libnvidia-ml.so.1, which nvidia-driver ships natively under the same
#    name). nvml is opt-in: PROTON_NVIDIA_NVML=1 (PLAN.md item 18).
#  - Symlinks (default_pfx -> ../lib/wine/...) are copied as symlinks.
set -eu

src=$1
dst=$2

[ -d "$src/files" ] || { echo "install-release.sh: $src is not a Proton release" >&2; exit 1; }

keep_linux_elf='files/lib/wine/x86_64-unix/lsteamclient.so files/lib/wine/nvidia-libs/nvml/wine/x86_64-unix/nvml.so'

is_kept() {
	for k in $keep_linux_elf; do [ "$1" = "$k" ] && return 0; done
	return 1
}

is_elf() {
	[ "$(head -c 4 "$1" | od -An -c | tr -d ' ')" = '177ELF' ]
}

cd "$src"
find . \( -type f -o -type l \) | sed 's|^\./||' | sort | while IFS= read -r f; do
	case "$f" in
	files/bin/*|files/lib/*-linux-gnu/*|files/lib/wine/i386-unix/*) continue ;;
	files/lib/wine/nvidia-libs/nvml/*) ;;                # wine-nvml: kept (see above)
	files/lib/wine/nvidia-libs/*|protonfixes/files/lib/*) continue ;;
	compatibilitytool.vdf|toolmanifest.vdf) continue ;;  # FreeBSD versions installed by the port
	*.orig|*.rej) continue ;;                            # leftovers from the launcher patches
	esac
	if [ -e "$dst/$f" ] || [ -L "$dst/$f" ]; then
		continue
	fi
	if [ -f "$f" ] && [ ! -L "$f" ] && is_elf "$f" && ! is_kept "$f"; then
		continue
	fi
	mkdir -p "$dst/$(dirname "$f")"
	if [ -L "$f" ]; then
		ln -s "$(readlink "$f")" "$dst/$f"
	else
		cp -p "$f" "$dst/$f"
	fi
done

# The prefix template (files/share/default_pfx) also holds EMPTY folders:
# users/steamuser/{AppData/Local/Temp,Desktop,Documents,...}, windows/temp,
# ProgramData, Fonts. The loop above only copies files and symlinks, so
# without this pass they were lost, and proton's copy_pfx (it walks this
# template) made prefixes without %TEMP%. Installers that unpack to %TEMP%
# then failed with "error (3)" (ERROR_PATH_NOT_FOUND), e.g. ffxivsetup.exe.
# Steam-started games hid this because steam.exe creates the user folders.
find files/share/default_pfx -type d | while IFS= read -r d; do
	mkdir -p "$dst/$d"
done

# Release scripts keep their mode bits; make sure the launcher is executable.
chmod 0755 "$dst/proton"
