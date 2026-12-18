# proton-cachyos-freebsd

[CachyOS's Proton](https://github.com/CachyOS/proton-cachyos) (Valve's Proton
with CachyOS's Wine and game fixes), built **natively for FreeBSD**. Wine runs
as a FreeBSD program, not under the Linux emulation layer. Steam on FreeBSD
(through `linux-steam-utils`) can use it as a compatibility tool.

It is also the game back end for [Hearth](https://github.com/xaturingAI/Hearth),
a native game launcher for the BSDs.

> **Early work.** It runs real games on one machine (FreeBSD 15.1, amd64,
> NVIDIA GTX 1060 on driver 580). Expect rough edges, and expect to read
> `PLAN.md`.

## What works so far

- Wine, DXVK and vkd3d-proton from the CachyOS release, with Wine built from
  source for FreeBSD as a port (`emulators/proton-cachyos`).
- Farlight 84 at 100–130 fps after the cross-process memory fix below.
- Final Fantasy XIV (DXVK), Battle.net and World of Warcraft.
- Steam's own launcher picks it up as a compatibility tool.

Still open: anti-cheat titles beyond NetEase's protector (Easy Anti-Cheat in
Helldivers 2 gets partway; Tencent ACE), and Marvel Rivals hangs while
creating its D3D12 device. Details and the full debugging history are in
[`PLAN.md`](PLAN.md).

## What FreeBSD was missing, and what this repo adds

| Linux feature Wine uses | Here |
|---|---|
| `/dev/ntsync` (Windows sync objects in the kernel) | [`kmod/ntsync`](kmod/ntsync): a FreeBSD kernel module with the same ioctl interface |
| Syscall User Dispatch (catches raw Windows `syscall`s from anti-cheat/DRM code; without it the game dies with SIGSYS) | [`kmod/winesud`](kmod/winesud) (`/dev/winesud`) and Wine's SIGSYS handler patch |
| `process_vm_readv` (wineserver reading another process's memory) | Wine patch `patch-server_ptrace.c` reads through `/proc/<pid>/mem` instead of stopping the whole game with ptrace for each read (this fixed Farlight 84's stutter) |
| Feral GameMode | [`tools/bsd-gamemode.sh`](tools/bsd-gamemode.sh): CPU energy hints, timer accuracy, powerd |
| Fossilize (Vulkan pipeline cache replay) | [`graphics/fossilize`](graphics/fossilize) port and [`tools/fossilize`](tools/fossilize) patch |
| Easy Anti-Cheat's Linux bridge needs | `eac-libc.c`, `eac-netfix.c` shims in the port's `files/` |

## Layout

```
emulators/proton-cachyos/   the port: Makefile, distinfo, files/patch-* (Wine), files/proton/ (Proton script)
  tests/                    small Windows test programs for the patches (see its README)
kmod/ntsync/                ntsync.ko: Windows sync objects in the kernel
kmod/winesud/               winesud.ko: Syscall User Dispatch
graphics/fossilize/         Fossilize port
tools/                      bsd-gamemode.sh, Fossilize FreeBSD patch
PLAN.md                     plan, status and debugging log
```

## Building

The port builds against a ports tree like any other port. Without
`/usr/ports`, point it at your own tree:

```sh
cd emulators/proton-cachyos
make PORTSDIR=$HOME/src/freebsd-ports DISTDIR=$HOME/src/distfiles package
```

Kernel modules (the kernel source must match the running kernel):

```sh
cd kmod/ntsync  && make SYSDIR=/usr/src/sys && sudo kldload ./ntsync.ko
cd kmod/winesud && make SYSDIR=/usr/src/sys && sudo kldload ./winesud.ko
```

Each module's README has its tests and how to install it for good.

## Licence

Our own code (kernel modules, scripts, port files, shims, tests) is under
the **GNU GPL v3** ([`LICENSE`](LICENSE)). The `files/patch-*` patches change
Wine and stay under Wine's licence (LGPL-2.1-or-later); Proton patches stay
under Proton's licence (BSD-3-Clause). `kmod/ntsync/ntsync.h` mirrors Wine's
`ntsync` interface header. Upstream code is downloaded at build time and is
not stored here.
