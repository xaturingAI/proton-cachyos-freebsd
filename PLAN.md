# Proton-CachyOS on FreeBSD: port plan and status

Target: proton-cachyos release `cachyos-11.0-20261015-slr` (latest release with
published binaries as of 2026-12-04), its Wine is
`CachyOS/wine-cachyos` tag `cachyos-11.0-20261015-proton`.
Hardware: GTX 1060 Mobile (Pascal), proprietary NVIDIA driver, Vulkan.

**Current focus (2026-12-14):** Hearth is on a short break; work is on this
port and NVIDIA on FreeBSD: NVAPI (Reflex; DLSS only if NVIDIA ships NGX),
game sound through the desktop sound server, then the rest of
`.claude/skills/freebsd-gaming-ports/reference/roadmap.md` (its "Missing in
our Proton" table is the checklist). OpenBSD/NetBSD after FreeBSD is ready.

## The approach (and why it is quick)

FreeBSD already has a working native build of Valve's Proton Wine:
`emulators/wine-proton` (11.0-3). It builds Wine as a FreeBSD program with the
new WoW64 mode (`--enable-archs=i386,x86_64`), so **32-bit games need no lib32
Wine at all**. CachyOS's Wine is a fork of the same tree, so the port reuses
that work:

1. **Wine**: build `wine-cachyos` natively with the wine-proton recipe.
   All 10 FreeBSD patches from wine-proton were tested here against the
   CachyOS tree: 9 apply as-is, 1 (`signal_x86_64.c`) needed rebasing because
   CachyOS has newer upstream syscall-dispatch code (rebased, applies cleanly).
   A scan of Linux-only APIs (epoll, prctl, futex, /proc, ...) found nothing new
   versus Valve's tree that is not already `#ifdef`'d.
2. **Windows-side parts**: DXVK, vkd3d-proton, dxvk-nvapi, steam.exe/umu.exe,
   the default prefix, fonts. These are PE (Windows) files and run the same on
   FreeBSD, so they come from the official release tarball, not rebuilt.
   Linux ELF parts of the tarball (bundled GStreamer/ffmpeg, Linux Vulkan
   layers, lsteamclient.so etc.) are not installed.
3. **Launcher**: the CachyOS `proton` Python script, with 3 small FreeBSD
   patches (below). It already supports running games without Steam (umu
   mode), which `proton-cachyos-run` uses.

Result: one tree at `/usr/local/proton-cachyos` laid out exactly like a Proton
release, plus `/usr/local/bin/proton-cachyos-run`.

## What is in `emulators/proton-cachyos/`

| File | Purpose |
|---|---|
| `Makefile` | wine-proton recipe pointed at CachyOS/wine-cachyos, prefix moved into the Proton layout, release tarball as second distfile, plist generated at install |
| `files/patch-*` (10) | FreeBSD Wine patches from wine-proton; `signal_x86_64.c` rebased |
| `files/proton/patch-proton` | no `wine-preloader` on FreeBSD; NVIDIA detection via `kldstat`; don't auto-enable wine-nvml (its unix half is a Linux .so) |
| `files/proton/patch-utilities.py` | `is_driver_loaded()` uses `kldstat -q -n` on FreeBSD instead of `/proc/modules` |
| `files/proton/patch-protonfixes_checks.py` | fd-limit check reads `kern.maxfiles` instead of `/proc/sys/fs/file-max` (crashed before) |
| `files/proton-cachyos-run.in` | run any .exe without Steam |
| `distinfo` | release tarball checksum filled in; run `make makesum` to add the Wine source line |

Each patch is `__linux__`/`sys.platform`-guarded, so all are upstreamable.

## Verified here vs. not yet

Verified on the real machine (FreeBSD 15.1-RELEASE, 2026-12-05):
- `make makesum patch` succeeds in the ports framework (all 10 Wine patches,
  incl. the re-done `signal_x86_64.c` rebase, plus 3 launcher patches).
- CachyOS added `movb $1,0x340(%r13)` (Linux Syscall User Dispatch flag) to
  the three `%fs` restore blocks; the FreeBSD branches omit it.
- `install-release.sh` merge: native files win, only `lsteamclient.so` is kept
  as Linux ELF, default_pfx symlinks stay relative.
- Patched `utilities.is_driver_loaded` (kldstat) and fd-limit check run OK.
- No `ntsync.h` on 15.1-RELEASE: builds without ntsync (esync/server sync).

**Not yet verified: configure/compile** (needs build-dep packages).

## Steam route (linux-steam-utils)

The port also installs a Steam compat tool modelled on LSU's
`LSU_FreeBSD_Wine`: `run.sh` (Linux side) -> `lsu-linux-to-freebsd-env` ->
`freebsd-run.sh` -> `c6-shim-env proton`. `toolmanifest.vdf` has no
`require_tool_appid`, so Steam does not try pressure-vessel. Register with
`ln -sfn /usr/local/proton-cachyos ~/.steam/steam/compatibilitytools.d/proton-cachyos`.

## Building here (no /usr/ports on this machine)

A sparse ports tree lives at `~/src/freebsd-ports`; build in place:

    cd emulators/proton-cachyos
    export PORTSDIR=$HOME/src/freebsd-ports DISTDIR=$HOME/src/distfiles WRKDIRPREFIX=$HOME/src/work
    make                      # as user
    sudo -E make install      # or: make package, then pkg add

## Your machine: required setup (GTX 1060 = Pascal)

NVIDIA dropped Pascal in driver 590. The default `x11/nvidia-driver` in ports
is now 620.x, which **will not drive a GTX 1060**. Use the 580 legacy branch:

    pkg install nvidia-driver-580 vulkan-tools   # (+ nvidia-drm-kmod-580 for KMS/Wayland)
    sysrc kld_list+="nvidia-modeset"
    vulkaninfo --summary                          # must list the GTX 1060

Sync primitives (checked against the wine-cachyos 20261015 source, 2026-12-06):
this tree has **no esync at all** (Proton 11 removed it). Only fsync
(`dlls/ntdll/unix/fsync.c`, Linux `futex_waitv`, compiled out here) and ntsync
(`server/inproc_sync.c`, needs a `/dev/ntsync` kernel driver) remain. On this
FreeBSD 15.1-RELEASE box there is no ntsync header, module or man page, so the
build uses plain wineserver sync. The earlier note that FreeBSD got
`ntsync(4)` in main/stable-15 could not be confirmed.

**Our own ntsync driver: `kmod/ntsync/`** (see its README.md). Same ioctl ABI as
Linux, so Wine's bundled `ntsync_tmp.h` (patched by
`files/patch-*ntsync__tmp.h` to build on FreeBSD) talks to it unchanged.
Status 2026-12-06: builds with `-Werror` against releng/15.1 3eb35a58 (the
running kernel). Not yet loaded/tested (needs sudo). The installed
proton-cachyos package (built 2026-12-05 22:20) has NO ntsync code in it;
rebuild the port to pick up the header patches.

## Build and test ladder

    cp -R emulators/proton-cachyos /usr/ports/emulators/
    cd /usr/ports/emulators/proton-cachyos
    make makesum
    make install clean          # 1-2 h on a laptop CPU

1. `/usr/local/proton-cachyos/files/bin/wine --version`
2. `proton-cachyos-run notepad` style test: `GAMEID=test proton-cachyos-run /path/to/small.exe`
   (creates `~/.local/share/proton-cachyos/prefixes/test`)
3. DXVK: a D3D11 demo with `DXVK_HUD=full`; D3D12 demo with `VKD3D_DEBUG=warn`
4. A real game: `PROTON_LOG=1 GAMEID=umu-<steam appid> proton-cachyos-run game.exe`
   (log lands in `$HOME/steam-<appid>.log`; any GAMEID that is not `umu-<number>` logs as `steam-0.log`)

## Expected first problems (fix in this order)

1. **ffmpeg**: wine-proton pins `multimedia/ffmpeg4`. CachyOS's `winedmo` may
   need newer FFmpeg APIs. If `dlls/winedmo` fails to compile, drop the
   `ffmpeg4` paths and use `multimedia/ffmpeg`.
2. **Other C errors**: paste the first error; most will be the same class as
   the existing patches (Linux-only syscall, missing `#ifdef __FreeBSD__`).
3. **Plist**: generated at install time, so no plist mismatches; tidy into a
   static `pkg-plist` (`make makeplist`) once it builds.

## Known limits (by design, for now)

- No Linux Vulkan layers: CachyOS low-latency layer, vkReflex, vkBasalt,
  pyroveil (all Linux .so). DXVK/vkd3d-proton themselves work.
- No wine-nvml / NVENC / CUDA bridges (Linux .so unix halves).
- Steam overlay, Steam Input, Steam client bridge: not in standalone mode.
- 32-bit OpenGL games run through WoW64 thunks: work, but slower.
- DXVK on Pascal is fine; vkd3d-proton (DX12) on Pascal works but is slow
  in heavy titles; that is a GPU limit, not a FreeBSD one.

## Next phases

1. Build on real FreeBSD, fix first errors, freeze `pkg-plist`.
2. Steam integration: a compat tool for `games/linux-steam-utils` (Linuxulator
   Steam), modelled on its "FreeBSD Wine" tool, pointing at this tree.
3. Fully-from-source variant: build DXVK, vkd3d-proton, dxvk-nvapi with
   mingw-w64 from ports instead of the release tarball.
4. Send the rebased signal patch to the wine-proton maintainer and the
   launcher patches to CachyOS.

## Debugging log (2026-12-06)

Setup facts: Steam (LSU) runs as user `nohearth-games`; library at
`/mnt/tank/SteamLibrary`. Farlight 84 = 1928420 (launcher
`start_protected_launcher.exe`, prefix has `ProgramData/NeteaseWinDev`),
Infinity Nikki = 3164330 (Tencent ACE: `ACE-BASE.sys` in system32/drivers).
Compat-tool stderr: `~nohearth-games/.cache/proton-cachyos/last-launch.log`.

Found:
1. **QueryWorkingSetEx bug (fixed: `files/patch-dlls_ntdll_unix_virtual.c`)**.
   The libprocstat path marked every anonymous page `Valid=0` because FreeBSD
   >= 13 reports anon memory as `KVME_TYPE_SWAP`. Anti-cheat/DRM use this API
   for integrity checks. Replaced with `mincore(2)` (verified on this box:
   touched pages incore=1, untouched=0, same as Linux pagemap).
2. `wineserver: file_set_error() can't map error: Cannot allocate memory`
   repeats during SOMA under Steam; not reproduced with `cmd /c ver`. Needs a
   ktrace of wineserver during a real game launch.
3. Ghostrunner (non-Steam shortcut) log: `err:steamclient ... Failed to connect
   to Steam`, and a crash in NVIDIA's present path at shutdown
   (`vkQueuePresentKHR Exception 0xc0000005`).

4. **Game logs (PROTON_LOG=1 launch options work, 2026-12-06 01:2x)**:
   - Farlight 84: launcher -> `SolarlandClient.exe` ->
     `SolarlandClient-Win64-Shipping.exe` crashes (CrashReportClient starts),
     launcher exits 1.
   - Marvel Rivals (2767030): `MarvelRivals_Launcher.exe` dies with
     0xC0000005 (access violation); UniCrashReporter runs twice.
   - Helldivers 2 (553850): `start_protected_game.exe` (Easy Anti-Cheat EOS bootstrapper; was GameGuard in older builds) exits
     without starting the game; Steam wrapper exits 1.
   - No anti-cheat kernel driver (.sys) gets loaded in any of the three.

5. **Test run 2026-12-06 03:31-03:33 (Farlight 84, Marvel Rivals)**.
   ntsync was NOT in play: `/dev/ntsync` absent, module not loaded, and the
   installed package (built 01:19) has no ntsync code. Rebuild port + kldload
   before testing sync again.
   - **Farlight 84: killed by SIGSYS.** `/var/log/messages`:
     `pid 8905 (wine) ... exited on signal 12` at 03:32:08, the exact moment
     the log of `SolarlandClient-Win64-Shipping.exe` stops (no
     NtTerminateProcess, no SEH exception). The game rendered ~20 s (loading
     screen) first. The 01:21-01:22 runs died the same way.
     Cause: the game/protector runs a raw `syscall` instruction with a
     Windows NT syscall number (Wine uses real Windows numbers, e.g.
     NtQueryInformationProcess=0x19). Linux catches these with Syscall User
     Dispatch -> SIGSYS -> `sigsys_handler` (signal_x86_64.c:2839, compiled
     only for `__linux__`/`__APPLE__`). FreeBSD has neither, so the number
     goes straight to the FreeBSD kernel: unused slots (nosys) send SIGSYS
     and kill the process; used slots silently run the WRONG FreeBSD
     syscall (0x19 -> geteuid, NtClose 0x0f -> chmod, 0x0a -> unlink ...).
     (Correction, item 7: Wine's own x64 ntdll.dll stubs DO execute `syscall`, e.g.
     ZwQueryInformationProcess at ntdll+0x54dae, unless KUSER_SHARED_DATA+0x308 bit 0 is set.)
     Confirm the number: `sudo sysctl kern.lognosys=2`, launch, `dmesg | grep nosys`.
   - **Marvel Rivals: AV in launcher protector.** Launcher ran 18 s, mapped a
     second clean copy of ntdll.dll from disk (anti-tamper syscall-number
     harvest), then a `rep movs` in unpacked protector code (0x142170000
     region) wrote into read-only page 0x1423CB000 -> c0000005, exit
     0xC0000005. Needs a `+virtual` run to see the NtProtectVirtualMemory
     history of that range. Possibly the same raw-syscall problem.
   - Also: `try_map_free_area mmap() ENOMEM 0x7fffffd10000-0x7ffffffe1000`:
     FreeBSD keeps the stack reservation/shared page at the top of user VA.
     Wine falls back lower; not fatal.

   **Next big item: FreeBSD "syscall user dispatch" in our kmod.** Plan: a
   per-process cloned `sysentvec` whose `sv_fetch_syscall_args` reads a
   per-thread selector byte (Wine's `thread_data->syscall_dispatch`, the
   `movb $1,0x340(%r13)` the FreeBSD branches currently drop); if BLOCK, route
   to a handler that posts SIGSYS (si_addr=rip) and returns EJUSTRETURN so
   rax/rip are preserved; then enable `sigsys_handler` for FreeBSD in Wine.

6. **winesud (2026-12-06): FreeBSD Syscall User Dispatch, written.**
   `kmod/winesud/` (see its README). Per-process clone of the sysentvec
   with a hooked `sv_fetch_syscall_args`; per-thread selector + up to 8
   allowed ranges in thread OSD; blocked syscalls get SIGSYS
   (si_code 2, si_trapno = number, si_addr = insn) via EJUSTRETURN so
   registers stay intact. Builds -Werror against releng/15.1. Userland test
   `kmod/winesud/tests/winesud_test.c` written, NOT yet run (needs kldload).
   Wine side merged into `files/patch-dlls_ntdll_unix_signal__x86__64.c`
   (17 hunks): sigsys_handler enabled on FreeBSD (first version returned to rip, not
   rip+0xb: WRONG, fixed in item 7), selector flips in init/leave_handler and the dispatchers
   (verified in objdump: 2x ALLOW, 3x BLOCK), per-thread ioctl in
   init_syscall_frame, allowed ranges libsys/libc/libthr/ld-elf/ntdll.so.
   signal_x86_64.o compiles in the real port tree.
   Boot: install both .ko to /boot/modules, `sysrc kld_list+="ntsync winesud"`.

7. **Test run 2026-12-06 ~04:50 with ntsync + winesud loaded; three fixes.**
   Runs of 1928420, 2767030, 3164330: `ntsync: up and running.`, 80
   `winesud_range_cb` registrations, so both modules work in real games.

   a) **Farlight 84: SIGSYS return address off by 0xb (fixed, compiles).**
      winesud catches the raw syscalls (915 `sigsys_handler` hits), but:
      `5142.098:0190:0194 sigsys_handler SIGSYS, rax 0x19, rip 0x6fffffd64db0`
      (ntdll.dll+0x54db0, right after `syscall` in ZwQueryInformationProcess,
      called from NetEase `llhpbase.dll`+0x48168), then
      `c000001d (EXCEPTION_ILLEGAL_INSTRUCTION) addr=00006FFFFFD64DA9`, then
      SIGSYS at the same rip in llhpbase.dll with `rax 0xc0000008` (an NTSTATUS
      run as a syscall number), and the game exits 0xC0000005 at 5142.108.
      Cause: the dispatcher always does `subq $0xb,0x70(%rcx)` after
      `__wine_syscall_dispatcher_prolog_end` (the "Legends of Runeterra" return
      adjustment). Upstream sigsys_handler sets `frame->rip = rip + 0xb` to
      cancel it; our FreeBSD hunk set `frame->rip = rip`, so every caught
      syscall resumed 0xb bytes early (0x...da5: `04 25` `08 03` then `fe 7f 01` = #UD
      at 0x...da9, matching the log). Fix: FreeBSD uses `rip + 0xb` like Linux
      (`files/patch-dlls_ntdll_unix_signal__x86__64.c`, regenerated with
      `make makepatch`). `signal_x86_64.o` rebuilt in the work tree:
      `addq $0xb,%rax` in sigsys_handler. **Needs: port rebuild + install, then
      a Farlight 84 run with `PROTON_LOG=+seh,+loaddll,+process`.**
      Expect: no c000001d at ntdll+0x54da9, no `rax 0xc0000008` SIGSYS loop.
      Probably also fixes Marvel Rivals' launcher AV (item 5), same protector family.

   b) **Helldivers 2 is Easy Anti-Cheat (EOS), and the EAC runtime is missing.**
      Game dir has `EasyAntiCheat/` (EasyAntiCheat_EOS_Setup.exe, Settings.json
      -> `bin/helldivers2.exe`). No "Proton EasyAntiCheat Runtime" (appid 1826330)
      in any library, and `PROTON_EAC_RUNTIME` is not in the log env.
      Wine needs it: `loader.c:set_dll_path()` adds `$PROTON_EAC_RUNTIME/v2/lib64/`
      to the dll path; `loadorder.c` loads the builtin `easyanticheat_x64.dll`
      bridge only when `easyanticheat_x64.so` exists next to the game's dll.
      Fixes (written, not yet tested):
      - `files/toolmanifest.vdf`: added `"compatmanager_layer_name" "proton"`
        (Valve's Proton and the CachyOS release both have it; our manifest did
        not). Hypothesis: this tells Steam the tool is Proton, so it installs the
        EAC/BattlEye runtimes and sets `PROTON_EAC_RUNTIME`. If Steam misbehaves
        with it, remove the line; the fallback below still works.
      - `files/freebsd-run.sh.in`: if Steam did not set them, find
        `*EasyAntiCheat Runtime*` / `*BattlEye Runtime*` in
        `STEAM_COMPAT_LIBRARY_PATHS` and `libraryfolders.vdf` libraries and export
        `PROTON_EAC_RUNTIME` / `PROTON_BATTLEYE_RUNTIME`. Logged in
        `last-launch.log`. Tested with a fake library (path with spaces): OK.
      - Install the runtime by hand once, in the Steam client as nohearth-games:
        `steam steam://install/1826330` (or Library > Tools > "Proton EasyAntiCheat Runtime").

   c) **The EAC bridge's Linux .so should load through libc6-shim (evidence).**
      Same mechanism already works for the Steam bridge: the Linux ELF
      `x86_64-unix/lsteamclient.so` loads in our native Wine under `c6-shim-env`
      and itself loads the Linux host lib:
      `4542.701:0020:0024 steamclient_init Loaded host steamclient from
      "/home/nohearth-games/.steam/steam/linux64/steamclient.so"` (Helldivers log).
      So no loader change is expected for EAC. Risks to check after (b):
      the EAC Linux .so may read `/proc/self/*` (not mounted for native
      processes) or need glibc symbols libc6-shim lacks: look for
      `load_builtin_unixlib failed to load ".../easyanticheat_x64.so"` and
      `SHIM_DEBUG=1` output in last-launch.log.

   Not anti-cheat, noted: `wineusb.so` is not built (no libusb), so
   `err:wineusb:DriverEntry ... Failed to initialize Unix library, status
   0xc0000135`, followed by `c0000005 addr=FFFFEFFFFEB8C155` in winedevice.exe at
   startup in every game. Harmless for now; build with libusb to silence it.

   **Next run order:** rebuild + install port (7a/7b), install EAC runtime,
   then Farlight 84 and Helldivers 2 with
   `PROTON_LOG=+seh,+loaddll,+process,+module %command%`.


8. **Results 2026-12-06 05:3x-05:58 and Linux syscall emulation for EAC.**
   - **Farlight 84 WORKS**: boots, a bot match played (user report, 05:38 launch).
     Confirms 7a (SIGSYS +0xb). Its log grew to 6.7 GB with heavy channels:
     launch it without PROTON_LOG from now on.
   - EAC runtime installed by hand (Library > Tools). It lands in
     `~nohearth-games/.steam/steam/steamapps/common/Proton EasyAntiCheat Runtime`
     (`v2/lib64/easyanticheat{,_x64}.{dll,so}`, `.so` = Linux ELF). Steam did NOT
     auto-install it and did not set PROTON_EAC_RUNTIME (compat_log maps 1826330 to
     "native"); our freebsd-run.sh finder set it (also found the BattlEye runtime).
     `steam.exe`: `setup_eac_bridge Found easyanticheat runtime`.
   - **Helldivers 2 still fails, now later.** EAC's own log
     (`pfx/drive_c/users/steamuser/AppData/Roaming/EasyAntiCheat/<product>/<deployment>/anticheatlauncher.log`,
     read this first for EAC) says: `System name: 'linux64'`, downloads the linux64
     module (12 MB, HTTP 200), `Starting Wine module mapping, Wine version: 11.0.`,
     `Failed to map the anti-cheat module.`, exit 206.
     Wine log at that moment: `7959.218:0158:0194 sigsys_handler SIGSYS, rax 0x13f,
     rip 0x700100000011`. 0x13f = Linux `memfd_create`. The bootstrapper runs with
     `hacks_init Hack native syscalls.` (WINE_HACK_NATIVE_SYSCALLS=1, set by Proton
     for EAC) and issues raw **Linux** syscalls from 0x7001'0000'0000+. Linux Wine
     lets those reach the kernel (prctl range 0x700100000000-0x7fffffff0000); our
     FreeBSD branch had no such case, so it ran them as NT syscalls.
   - **Fix (written, compiles, not tested): `linux_syscall_emulate()`** in the
     signal patch. On FreeBSD, `hack_native_syscalls && rip>>32 > 0x7000` SIGSYS
     -> run the FreeBSD equivalent and return Linux-style `rax` (value or -errno),
     rcx=rip, r11=rflags. Implemented: read write close fstat lseek mmap mprotect
     munmap pread pwrite madvise(no-op) dup getpid fcntl(incl. seals) ftruncate
     readlink gettid openat (`/proc/self/fd/N` -> dup) newfstatat readlinkat
     memfd_create, with flag/errno/struct-stat translation. Anything else logs
     `unimplemented Linux syscall N (...)` under +seh and returns -ENOSYS.
     **Next: rebuild/install, run Helldivers 2 with `PROTON_LOG=+seh,+loaddll,+module`,
     then grep `Linux syscall` / `unimplemented Linux syscall` and read
     anticheatlauncher.log.** Expect several rounds adding syscalls.
   - Housekeeping: old Wine process trees (wineserver from ~04:40 and ~05:38) were
     still running as nohearth-games; kill them before a new launch.

9. **EAC module mapping, round 1 (2026-12-06 06:12).** The emulator works:
   `linux_syscall_emulate Linux syscall 319 (...) = 0x2e` (memfd_create -> fd 46),
   `syscall 1 (0x2e, ..., 0xb74a60) = 0xb74a60` (writes the 12 MB linux64 module),
   `syscall 39 = 0x9010` (getpid), then `unimplemented Linux syscall 2` (open):
   EAC reopens the module, almost surely as `/proc/<pid>/fd/46`. Still exit 206.
   Added (compiles, package rebuilt, untested): open, stat, lstat, access,
   get{u,g,eu,eg}id, getppid, clock_gettime (clockid map), getrandom;
   `/proc/<own pid>/fd/N` handled like `/proc/self/fd/N`; reopen = dup + rewind to
   offset 0 (Linux reopen gives a fresh offset; dup would read at EOF after the
   write); trace lines now print the path argument.


10. **Marvel Rivals (2767030), 2026-12-06 06:25: launcher now gets further.**
    Before: launcher AV in protector code early (item 5). Now (with 7a) it runs
    ~63 s and shows "Initialization error 1". Sequence in pid 017c, thread 0180:
    maps a 2nd clean copy of ntdll.dll (`relocating ... ntdll.dll ... mapped at
    0x7fffff8d0000`; first tried 0x7fffffd10000 -> `try_map_free_area ENOMEM`), then
    two raw syscalls `SIGSYS, rax 0x50` from 0x1426da04d and 0x14271117b (0x50 =
    NtProtectVirtualMemory in Wine's ntdll numbering, harvested from that copy),
    then at once `NtRaiseHardError 0x50000018` = the error box. After the box is
    closed: c0000005 reading 0x8 at 0x14267417D (null deref, follow-on).
    Hypothesis: the protector's direct NtProtectVirtualMemory returns something it
    does not accept (status, or the region/old-protection it sees), FreeBSD-specific
    (VA layout or mprotect semantics). **Next: run with
    `PROTON_LOG=+seh,+virtual,+loaddll,+process` to see both calls' args and results.**

11. **2026-12-06 06:36-06:45: two root causes found (EAC dlopen, winesud %r10).**
    a) **Helldivers 2 / EAC**: with the /proc emulation, EAC reads the whole
       fake `/proc/<pid>/maps` (60 KB) and then makes no more syscalls before
       "Failed to map". The bootstrapper's strings show its method:
       `/proc/%i/maps`, `libc.so`, `dlopen`, `dlsym`, `__libc_dlopen_mode`,
       `__libc_dlsym`, `/proc/self/fd/%i`: find a mapped "libc.so", read
       dlopen/dlsym from its in-memory ELF symbols, call
       dlopen("/proc/self/fd/N") on the memfd. First match on FreeBSD is
       `/lib/libc.so.7`, whose dlopen/dlsym are WEAK stubs (`nm -D`: `W dlopen`)
       that fail when called by address. Fix (written, unit-tested, not tested
       in game): `files/eac-libc.c` -> `x86_64-unix/eac-glibc/libc.so.6`, a stand-in
       exporting dlopen/dlsym/dlerror/dlclose/__libc_dlopen_mode/__libc_dlsym:
       `/proc/{self,pid}/fd/N` -> `fdlopen(N)`, Linux RTLD_* -> FreeBSD, NULL
       handle -> RTLD_DEFAULT, real functions via dlfunc(RTLD_NEXT) (no
       recursion). ntdll loads it (RTLD_LOCAL) in winesud_init() when
       WINE_HACK_NATIVE_SYSCALLS=1; the fake maps rename libc.so.7 to
       `libc-freebsd.so.7`. Standalone test: dlopen("/proc/<pid>/fd/4") of a
       memfd (offset at EOF, like EAC) loads and dlsym works.
       Expected next problem: the Linux module's own raw syscalls run from
       addresses below 0x7000'0000'0000 (FreeBSD maps libs at 0x8xx'xxxx'xxxx),
       so the hack-native range check would send them to the NT dispatcher.
    b) **Marvel Rivals / winesud bug**: with `+virtual`, the launcher's raw
       NtProtectVirtualMemory calls show the 4th one with process handle
       `0x1426d8cec` (should be -1) -> fails -> NtRaiseHardError ("Initialization
       error 1"). Cause in **kmod/winesud**: FreeBSD's fast_syscall_common
       (amd64/exception.S) stores the user %r10 in TF_RCX ("arg 4") and never
       writes TF_R10/TF_R11, so sendsig() gave Wine a stale %r10 (first NT
       argument; 4th Linux argument) and wrong %rcx/%r11. Fix: winesud_blocked()
       sets tf_r10 = tf_rcx, tf_rcx = tf_rip, tf_r11 = tf_rflags, PCB_FULL_IRET.
       New test 3b in `tests/winesud_test.c`; on the OLD loaded module it FAILS 4
       checks (reproduces the bug). New winesud.ko builds -Werror.
       **Needs: reload winesud, re-run winesud_test (expect ALL PASSED).**

12. **2026-12-06 06:58: both games past their anti-cheat check.**
    - **winesud %r10 fix confirmed**: `winesud_test` ALL PASSED on the new module
      (installed to /boot/modules). Marvel Rivals: no more "Initialization error 1",
      `NtRaiseHardError` count 0.
    - **Marvel Rivals now starts the game**: MarvelRivals_Launcher -> Marvel.exe ->
      `Marvel-Win64-Shipping.exe` (pid 02b4, 12675.6). CrashReportClient also
      starts, but that is UE's normal monitor process, not a crash. The game
      then **hangs**: last line from any of its threads is
      `12689.681 vkd3d_init_device_caps: Not all relevant pipeline stages are
      supported by EXT_dgc`, i.e. during D3D12 device creation; no exit, no
      signal in /var/log/messages, launcher keeps polling until killed.
      Next: A/B with `PROTON_NO_NTSYNC=1` (ntsync deadlock?), and while hung
      `sudo procstat -kk <pid of Marvel-Win64-Shipping wine process>` to see
      where its threads sleep (ntsync ioctl vs nvidia).
    - **Helldivers 2 / EAC**: stand-in libc loaded (`eac_libc_load loaded EAC
      libc stand-in ...`), EAC read the maps, then `c0000094 INT_DIVIDE_BY_ZERO`
      at start_protected_game.exe+0x1D45D: a GNU-hash lookup dividing by
      nbuckets = 0. Cause: glibc rewrites in-memory .dynamic pointer entries
      (DT_GNU_HASH, DT_SYMTAB, DT_STRTAB, ...) to absolute addresses; FreeBSD
      rtld leaves them as base offsets (verified: DT_GNU_HASH d_ptr 0x458), so
      EAC read zeros near address 0. Fix: eac-libc.c constructor rewrites its
      own DT_HASH/GNU_HASH/SYMTAB/STRTAB/VERSYM/VERDEF/VERNEED to absolute
      (mprotect RELRO page RW, then back). Standalone test mimicking EAC (raw
      d_ptr, GNU-hash lookup of "dlopen", call it): nbuckets 2, dlopen found,
      call loads libm. Package rebuilt, untested in game.

13. **2026-12-06 07:2x runs.**
    - **Helldivers 2: my own bug.** The 07:07 package's eac-libc constructor
      crashed: `Exception 0xc0000005 at ... eac-glibc/libc.so.6 + 0x938` (write to
      .bss `real_dlopen`). The port build links without RELRO, so .dynamic shares
      a page with .got/.data/.bss; the fix_dynamic code set that page back to
      PROT_READ. Fixed: only restore PROT_READ when the page is inside
      PT_GNU_RELRO, else leave RW. Tested with -O2 (RELRO), the port flags +
      `-z norelro`, and `-z relro -z now`: EAC-style lookup + call works in all
      three; the old build crashes in the same test. Package rebuilding.
    - **Marvel Rivals hang, procstat -kk (user, during the hang):** all worker
      threads sleep in `ntsync_wait` (idle, normal); **GameThread is in
      `vm_fault_allocate <- vm_fault <- trap_pfault`**, a page fault in native code,
      right after vkd3d's last log line (before vkCreateDevice in the NVIDIA
      driver). No Wine-handled fault logged. Machine: 31.8 GB RAM, **ZFS ARC 18.6 GB
      (vfs.zfs.arc.max = 0, unlimited), no swap configured**. Hypothesis: the
      page fault waits for free pages while ARC shrinks (no swap to fall back on).
      Test: cap ARC (`sysctl vfs.zfs.arc.max=8589934592`) and retry; during a hang,
      sample `procstat -kk` twice + `top -H` to tell "waiting for memory" (low CPU,
      same stack) from a fault loop (high system CPU).
      This run still used `+virtual` and had ntsync on (`ntsync: up and running.`).

14. **2026-12-06 07:41: EAC still divides by zero; it picked FreeBSD libc.**
    Helper loads fine now (`eac_libc_load loaded ...`), but same
    `c0000094 at start_protected_game.exe+0x1D45D`. Registers: base rdi=0x265035000,
    r12=0x243d8 = libc.so.7 DT_STRTAB, r15=0x2c0 = its DT_SYMTAB, r8=0x1d448 raw
    offset: EAC chose `/lib/libc.so.7` (shown as `libc-freebsd.so.7`), i.e. its
    name match is looser than "libc.so" (old glibc is `libc-2.31.so`). Fix (builds,
    unit-tested, not in game): fake maps rewrite every "libc" to "lib_c" in all paths
    except `/eac-glibc/` (`/lib/lib_c.so.7`, `lib_c6-shim/lib_c6.so`,
    `lib_cxxrt.so.1` ...). If EAC still picks libc.so.7, it is not using maps names
    (next guess: walking r_debug/link_map via DT_DEBUG).
    Marvel Rivals (ARC capped at 8 GB): user's `top` at 07:43 shows the game
    loading (main thread in `zio->i`, ZFS reads), not the earlier page-fault hang.
    Outcome of that run still to check.

15. **2026-12-06 08:11: EAC's Linux module loads and runs (lib_c fix worked).**
    No more divide-by-zero: EAC found the stand-in, dlopen'ed its module, and
    the module started. Then the log floods (6 GB in minutes): thread 0194 in
    pid 017c loops on `sigsys_handler SIGSYS, rax 0, rip 0x28ebd650c` ->
    `dump_syscall_fault ... returning to user mode ip=28ebd650c ret=c0000005`.
    Cause: the module's raw **Linux** syscalls (rax 0 = read) come from where
    FreeBSD mapped it (0x28e...), below the 0x7001'0000'0000 hack-native test, so
    they went to the NT dispatcher (NT 0 fails) and the module retried forever
    ("Initializing" never ends; the window survives Steam exit).
    Fix (builds, hook test passes, not in game): eac-libc exports
    `eac_set_hooks`; ntdll passes `loading(on)` + `add_range(start,end)`. During
    the stand-in's dlopen, every trapped syscall on that thread is Linux (rtld and
    libc are winesud-allowed, so only the module's init can trap); afterwards its
    PF_X segments are registered (dlinfo + dl_iterate_phdr) and SIGSYS from them
    is emulated as Linux. Expect `unimplemented Linux syscall N` lines next.
    Note: don't relaunch while a flooding log is being read; Proton overwrites
    the log on each launch (two 6 GB runs were lost).
    Marvel Rivals with ARC capped at 8 GB: still hangs at the same vkd3d point
    (last game line `vkd3d_init_device_caps ... EXT_dgc`), so not memory
    pressure. Next: isolate vkd3d/NVIDIA device creation.

16. **2026-12-06 08:27: EAC's Linux module runs; libc6-shim aborts in setsockopt.**
    Package with code ranges installed (08:24). EAC log: `Starting Wine module
    mapping` -> `Launcher finished with: 208, 'Launch Error: 256'`. The module
    now runs its own checks (all emulated, see `scripts/eac-trace.sh 553850`):
    clock_gettime, getpid, open `/proc/<pid>/status` (ENOENT), `/tmp/eac.flag`,
    reads `/usr/local/proton-cachyos/version`, stats `/sys/class/dmi/id/
    {sys_vendor,product_name}` (ENOENT), container markers (`/run/host/
    container-manager`, `/.flatpak-info`, `/run/.containerenv`, `/.dockerenv`),
    fcntl O_NONBLOCK on a socket. Then **libc6-shim aborts**:
    `linux_to_native_so_opt: Unknown linux so option: 20` (Linux SO_RCVTIMEO)
    from shim `setsockopt+0x19b` -> abort -> exit status 1 = "Launch Error: 256".
    Fixes (built, unit-tested, NOT yet run in game):
    - `files/eac-netfix.c` + `eac-netfix.map` -> `eac-glibc/libeac-netfix.so`,
      loaded RTLD_GLOBAL by ntdll before the stand-in. Exports setsockopt/
      getsockopt ONLY as `@@GLIBC_2.2.5`, so FreeBSD code (FBSD_1.0) never binds
      to it. Translates the full Linux SOL_SOCKET table (SO_RCVTIMEO=20 ->
      0x1006, SO_SNDTIMEO=21 -> 0x1005, ...; Linux-only tuning like SO_PRIORITY/
      SO_MARK accepted and ignored; unknown -> ENOPROTOOPT instead of abort);
      other levels go to the shim via dlvsym(RTLD_NEXT, ..., "GLIBC_2.2.5").
      Test with a fake aborting shim: SO_RCVTIMEO lands (FreeBSD reads 5 s back),
      TCP level is forwarded, FreeBSD's setsockopt untouched; without netfix the
      same call aborts. Upstream: report SO_RCVTIMEO/SO_SNDTIMEO to libc6-shim.
    - `linux_virtual_file()` in the signal patch: `/proc/{self,pid}/status`
      (Name, Pid, PPid, **TracerPid: 0**, Uid/Gid, Threads from KERN_PROC_PID) and
      `/sys/class/dmi/id/*` from `kenv smbios.*` (sys_vendor, product_name,
      board_*, bios_*, chassis_*; *_serial/product_uuid give EACCES like Linux
      for non-root). open/openat return a memfd; stat/lstat/newfstatat/access
      give a Linux stat (0444 regular file). Standalone test: correct content
      (Acer / Predator G3-571 / Sienta_KLS), uuid -> -13, unknown paths untouched.
    Skill: new `reference/eac-wine-loader.md` (every EAC loader step, the
    FreeBSD fix, the log proof), `scripts/eac-trace.sh`, `scripts/rebuild-port.sh`.

17. **Missing Wine features in our build (found 2026-12-06).** The Makefile
    inherited from wine-proton `--without-usb --without-krb5 --without-gssapi
    --disable-kerberos`, but libusb (`/usr/include/libusb.h`,
    `libusb-1.0.pc`) and MIT Kerberos (`/usr/lib/libkrb5.so`,
    `libgssapi_krb5.so`) are in FreeBSD base. Effects today: every game logs
    `load_builtin_unixlib failed to load .../wineusb.so` then a c0000005 in
    winedevice.exe at startup, and `kerberos ... no Kerberos support, expect
    problems` (some launchers' auth / SSPI). Enabling them adds no new
    package dependencies. Needs a full reconfigure + rebuild (~1-2 h).

18. **Gaming tools: what FreeBSD has / lacks (pkg repo, 2026-12-06).**
    Have: mangohud 0.6.9, gamescope 3.13.8, winetricks, libinotify, vulkan-tools.
    Lack: vkBasalt, protontricks, umu-launcher, LatencyFleX, gamemode (Linux-
    specific), lutris/heroic/bottles. Best candidate: **wine-nvml natively**:
    `/usr/local/lib/libnvidia-ml.so` + `nvidia-smi` ship with nvidia-driver-580,
    so Proton's nvml bridge (which our launcher patch disables because only a
    Linux .so ships) could be built as a FreeBSD unixlib -> dxvk-nvapi gets real
    GPU info (some games and DLSS/Reflex detection query NVML). DLSS itself
    still needs libnvidia-ngx, which the FreeBSD driver does not ship.

19. **Overnight 2026-12-06 08:4x: more Linux syscalls, nvml, full rebuild with usb/krb5.**
    - `linux_syscall_more()` (signal patch), all unit-tested standalone against
      the same source: poll, readv/writev, sched_yield, nanosleep,
      clock_nanosleep (clockid map, returns -errno), kill/tgkill (signal 0 only),
      uname (reports Linux 6.12.0 x86_64: the module is Linux code), getcwd
      (length incl. NUL), gettimeofday, time, getrlimit/setrlimit/prlimit64
      (RLIMIT numbers differ: Linux NOFILE 7 = FreeBSD 8), sysinfo (struct
      sysinfo from hw.physmem/v_free_count/loadavg), ptrace (TRACEME -> 0,
      else EPERM), prctl (DUMPABLE, SET_NAME via thr_set_name, NO_NEW_PRIVS,
      PDEATHSIG, SET_PTRACER, GET_SECCOMP), sched_getaffinity, getdents64
      (FreeBSD dirent -> linux_dirent64; verified == `ls -a`), exit_group,
      faccessat/faccessat2 (AT_EACCESS/AT_SYMLINK_NOFOLLOW map).
      Virtual files added: /proc/self/comm, /proc/self/cmdline (KERN_PROC_ARGS),
      /proc/cpuinfo (hw.model + cpuid vendor, one block per CPU), /proc/meminfo.
    - **wine-nvml enabled as opt-in**: install-release.sh keeps the release's
      Linux `nvidia-libs/nvml/wine/x86_64-unix/nvml.so` (+ nvml.dll); it loads
      through libc6-shim like lsteamclient and dlopens libnvidia-ml.so.1, which
      nvidia-driver-580 ships natively. Turn on per game with
      `PROTON_NVIDIA_NVML=1 %command%`. Untested.
    - **Makefile: `--with-usb --with-krb5 --with-gssapi`** (removed
      `--without-usb/krb5/gssapi`, `--disable-kerberos`). configure linked its
      libusb test as -lusb-1.0 (Linux name); FreeBSD base is -lusb and has
      libusb_interrupt_event_handler, so CONFIGURE_ENV pre-answers
      `ac_cv_lib_usb_1_0_libusb_interrupt_event_handler=yes`. configure then
      found USB_LIBS=-lusb, libkrb5.so.122, libgssapi_krb5.so.122.
      Full build in a separate tree: `WRKDIRPREFIX=$HOME/src/work-full`
      (log `~/src/work-full/build.log`). The tested incremental tree
      (`~/src/work`) is untouched; its last package is saved as
      `~/src/packages/proton-cachyos-eac-netfix-0841.pkg`.

20. **Marvel Rivals "hang": maybe just very slow loading (hypothesis).**
    The Steam library `tank` is one USB external 5400 rpm HDD (`da0`, Seagate
    FireCuda X Vault, `geom disk list`); the NVMe `nda0` (pool nvbsd) has 385 GB
    free. UE5 games mmap their .pak files: the GameThread stuck in
    `vm_fault_allocate <- trap_pfault` and `top` showing `zio->i` both mean
    "waiting for the disk", and vkd3d logged "Cannot load existing on-disk cache
    due to driver version mismatch" (first start also builds shaders).
    Test: during the "hang" run `iostat -x -w 1 da0` (or `gstat -p`): ~100 %
    busy = it is loading, wait it out (try 10+ min) or move the game to the NVMe
    (Steam > Properties > Installed Files > Move install folder, after adding a
    library on the NVMe). If da0 is idle and the thread is still in vm_fault,
    it is a real hang (then: NVIDIA device memory mapping).

21. **Full build done (09:19) and smoke-tested.** Package:
    `~/src/packages/proton-cachyos-full-usb-krb5-nvml-eac.pkg` (usb, krb5,
    gssapi, netapi32, opt-in nvml, all EAC fixes incl. item 19). Staged Wine
    with a throwaway prefix (`wine cmd /c ver`, `+seh,+loaddll,+module`):
    boots, `Loaded L"C:\windows\system32\drivers\wineusb.sys": builtin`, no
    "failed to load wineusb.so", no "Failed to initialize Unix library".
    **Correction:** the startup `c0000005 at FFFFEFFF...C155` is NOT caused by
    wineusb (item 7 note was wrong): it still happens (3x in 0070, also 00f8,
    0118, 0120), `info[0]=8` = execute fault, `rip=ffffeffffdfdc155`: a call
    through a garbage pointer, low 32 bits change with ASLR, high bits fixed.
    Wine handles it and games run (Farlight). Open, low priority.
    Fallback if the full package misbehaves:
    `~/src/packages/proton-cachyos-eac-netfix-0841.pkg` (EAC fixes up to item 16,
    old configure).

22. **2026-12-06 21:28: Helldivers 2, full package (21:21 install): no shim abort,
    still `Launch Error: 256`.** EAC log: `Starting Wine module mapping` (24.787)
    -> `Launch Error: 256` (24.808). Proton log, thread 0158:0198: every step of
    item 16 now succeeds: faked `/proc/<pid>/status` (188 bytes),
    `/sys/class/dmi/id/{sys_vendor,product_name}` faked from kenv, container
    markers ENOENT. Only miss: `/proc/1/comm` "not emulated" (65022.338).
    Then fcntl(0x2f, F_GETFL)=O_RDWR, F_SETFL O_RDWR|O_NONBLOCK, F_SETFL O_RDWR
    (65022.338), and close(0x2f) 0.17 s later (65022.511). fd 0x2f was created by
    a libc6-shim call (socket(), not a raw syscall), so the connect/poll/send/recv
    between are invisible in the Wine log. No crash, no abort, no unimplemented
    syscall: the module returned an error and its thread exited normally
    (LdrShutdownThread 65022.521).
    Hypothesis: the module's network step (non-blocking connect with a
    timeout, the socket that used to abort on SO_RCVTIMEO) fails through the shim.
    Next: ktrace the launch to see the socket's address and errno; fake
    `/proc/1/comm`.

23. **2026-12-06 21:45: ktrace of the EAC bootstrapper (Helldivers 2).** First
    try with `ktrace` in Steam launch options failed: launch options run in the
    Linuxulator shell, which cannot start FreeBSD binaries (run.sh needs
    `lsu-linux-to-freebsd-env`). New `scripts/eac-ktrace.sh` (run with sudo
    before Play) attaches to `start_protected_game` instead; that worked.
    Module thread 37421/193335, t=11.62..11.81 s (all libc6-shim calls visible):
    - checks as in item 22, then `/etc/os-release` (HyprBSD, ID_LIKE=freebsd),
      `/etc/hosts`, `/etc/resolv.conf`;
    - DNS over UDP to 75.75.75.75:53, route probes (UDP connect + getsockname)
      to 104.18.124.108 / 104.18.125.108;
    - TCP 104.18.124.108:443 non-blocking connect via kqueue (epoll-shim),
      SO_RCVTIMEO/SO_SNDTIMEO now accepted (**netfix works**), full TLS
      handshake, 987-byte request, 686-byte reply, close_notify, close;
    - module unmapped, thread exits -> `Launch Error: 256`.
    So nothing fails locally any more: the module completes its exchange with
    EAC's backend and then reports failure. The TLS payload cannot be read.
    Only anomaly left vs Linux: `getppid()` = 1 (Wine double fork; the Steam
    reaper is not our parent) and `/proc/1/comm` -> ENOENT, which never
    happens on Linux.
    Fix (builds): `proc_other_sub()` + `linux_virtual_file()` serve
    `/proc/<other pid>/comm` and `/status` with real KERN_PROC_PID data
    (pid 1 -> "init", real TracerPid/PPid/uids); missing pid -> ENOENT.
    If 256 stays after this, the remaining difference is what the module
    reports to the server (the OS itself), which is not something to disguise.

24. **2026-12-06 22:00: /proc/1/comm fix ran; still 256; EAC probes its parent.**
    Package 21:57. Log: `faked "/proc/1/comm": 5 bytes` ("init"), then a
    second getppid() = 1 and `Linux open of "/proc/1/cmdline": not emulated`.
    EAC inspects its parent process. On Linux the parent is Steam's reaper
    (PR_SET_CHILD_SUBREAPER adopts Wine's double-forked processes); here it is
    init, so the Linuxulator reaper's subreaper status does not reach the
    FreeBSD process tree (not verified why).
    Fixes (builds):
    - `files/proton/patch-proton`: on FreeBSD the proton script calls
      `procctl(P_PID, self, PROC_REAP_ACQUIRE)` so it adopts Wine's orphans
      (tested: a double-forked grandchild reports the python pid as ppid).
      Side effect: exited Wine processes stay zombies until proton exits.
    - `/proc/<other pid>/cmdline` from KERN_PROC_ARGS (real data).

25. **2026-12-07: Farlight 84 gameplay "frame skipping". Cause is on the PC, not the network.**
    Log of the 02:55 run is 2.4 GB (`+vulkan` and `+seh` tracing on). Frame times
    from `thunk64_vkQueuePresentKHR` in the last 20 MB (1515-1525 s): 186 frames,
    average 55.6 ms (~18 fps), 42 frames over 50 ms, one freeze of 1449 ms
    (1515.813 -> 1517.262; render thread 0304 nearly silent, so it waited on
    something: shader compile, GPU, or a lock). Network: Wi-Fi (ath10k, ch 44)
    ping to router 2.8 ms avg / 0 % loss, to 1.1.1.1 19 ms avg (max 40 ms) while idle.
    Two costs found:
    a) Debug logging: `+vulkan` logs every Vulkan call (104k lines/30 s) and every
       line takes Wine's debug lock and writes synchronously. First A/B: run with no PROTON_LOG.
    b) winesud trap rate: game thread 03e4 (NetEase protector) issues raw
       NtReadVirtualMemory (0x3f) syscalls from rip 0x6fffffd65270, about 1815/s
       for the whole session. Each one is a kernel trap, a SIGSYS delivery, the handler,
       and sigreturn. Likely a few % of one core, not the main cost. Possible
       later fix: let winesud dispatch these without a signal.
    Status: hypothesis; needs a run without tracing, with DXVK_HUD/VKD3D frame-time overlay.

26. **2026-12-07 18:45-18:55: Farlight 84 stutter, root cause: wineserver ptrace-stops the game.**
    Run 18:45 (still `+vulkan,+seh` logging). Gameplay 2561-2587 s: 1526 frames,
    avg 17.0 ms (59 fps) but spread 4-40 ms, 170 frames > 25 ms; map change
    ("Clearnupworld", 2590.87) froze 1.2-1.5 s several times (game on the USB HDD).
    Live, mid-match: `top -H` showed **every thread of the game (pid 16141) in
    state STOP**, wineserver at 36 % CPU; 64/200 `ps -o state` samples = T
    (**stopped 32 % of the time**). Cause: FreeBSD has no process_vm_readv/writev,
    so server/ptrace.c read/write_process_memory falls back to PT_ATTACH (stops
    the WHOLE process on FreeBSD; Linux stops one thread), waitpid, one
    PT_READ_D per long, PT_DETACH, on every cross-process
    NtRead/WriteVirtualMemory (NetEase protector / launcher polling the game).
    Measured: ptrace attach+read+detach 38 us on a 1-thread process;
    Wine ReadProcessMemory (8 bytes, other process) on the installed package
    **1138 us/call**. linprocfs `/compat/linux/proc/<pid>/mem` (proc_rwmem,
    same p_candebug check) reads a running process in 1.7 us without stopping it.
    Fix: `files/patch-server_ptrace.c`: FreeBSD read/write_process_memory_vm via
    `/proc/<pid>/mem` (procfs) or `/compat/linux/proc/<pid>/mem` (linprocfs,
    already mounted for Steam), ptrace only if neither is mounted.
    Test: scratchpad `rpm.exe` (CreateProcess child, 5000 ReadProcessMemory,
    WriteProcessMemory marker -> child exits 7).
    **Result (staged build 18:58): 1138 -> 16 us per read (71x), 0 failures,
    write OK (child exit 7).** Package saved as
    `~/src/packages/proton-cachyos-ptrace-procmem.pkg`. Pending: in-game run
    (expect no STOP state in `top -H`, steadier frame times).
    Also new: `tools/bsd-gamemode.sh on|off|status` (EPP 0,
    timecounter.alloweddeviation 0, powerd stop; restores on off).
    Other costs (smaller): `+vulkan` logging (~5000 lines/s), PROTON_USE_XALIA=1,
    winesud SIGSYS ~2400/s (same mechanism as Linux SUD, not FreeBSD-specific),
    CPU at 90-94 C with EPP 50, game on a 5400 rpm USB HDD.

27. **2026-12-07 19:03-19:16: Farlight 84 smooth (procmem patch), then closed after ~13 min.**
    Not a kernel kill (no `exited on signal`, no OOM in /var/log/messages).
    4453.456 thread 061c (Wwise audio thread; just before: `fixme:mmdevapi:
    SAC_GetMaxDynamicObjectCount` = ISpatialAudioClient) c0000005 writing
    0x100000003 in `Auro.dll`+0xbd60 (Wwise Auro-3D spatial audio plugin,
    `Plugins/Wwise/ThirdParty/x64_vc160/Release/bin`). CrashSight64.dll loads
    (game crash handler), main thread 0198 AVs on a garbage pointer at
    4453.638, process exits code 3 at 4455.416. "wineserver crashed" at the very
    end is a straggler client after shutdown (no wineserver signal in messages).
    Hypothesis: Wine's partial spatial audio path + Auro plugin. Next: if it
    repeats with Auro.dll again, try disabling 3D/spatial audio in game, then
    a Wine-side option to report spatial audio unavailable.
    Audio path: game user nohearth-games has no pulse/pipewire, so wineoss ->
    /dev/dsp1 directly; hw.snd.feeder_rate_quality=1 (low), vchans s16le:2.0 48k.
    **Gap found:** server/thread.c applies Windows thread priorities only on
    Linux (setpriority + RLIMIT_NICE) and macOS; on FreeBSD all game threads,
    audio included, run at one priority. FreeBSD can do it with
    rtprio_thread(RTP_SET, unix_tid, ...) from wineserver (tdfind any lwp,
    p_cansched; RTP_PRIO_REALTIME needs PRIV_SCHED_RTPRIO = mac_priority
    `realtime` group). Not written yet.

28. **2026-12-07 ~22:00: one account done; Farlight 84 at 100-130 fps, ~6 ms.**
    Steam and games now run as `nohearth` (no `nohearth-games` processes).
    Cause of the "no game opens" after the chown: HyprBSD's Steam menu entry
    (`hyprbsd extra steam open` -> `games_open` -> `doas -u <user>-games`)
    still started the old account's Steam, which could not use the re-owned
    prefixes. `~/.local/bin/steam-launch` now runs `/usr/local/bin/steam` as
    the user with HyprBSD's LSU settings (`LSU_EXTRA_PRELOAD=dummy-uvm.so`).
    Steam rewrote library 0 to `/home/nohearth/.steam/steam` itself.
    Result (user report): Farlight 84 100-130 fps, ~6 ms, vs 59 fps avg with
    4-40 ms frames in the 18:45 run (item 26). Contributing changes the same
    day: wineserver /proc/<pid>/mem patch (26), bsd-gamemode on (EPP 0,
    timer deviation 0), one account. Logging was still on (1.1 GB log).
    Logs now: `~nohearth/steam-<appid>-*.log`.

29. **2026-12-10 03:35: Silent Hill f (2947440): Steam says "running", no window.**
    No PROTON_LOG and no UE log (shipping build). Live inspection of pid 69444:
    GameThread at ~93% CPU, no RenderThread/RHIThread created yet. gdb (3 samples,
    same PC): `libvulkan_intel.so+? <- thunk64_vkBeginCommandBuffer (winevulkan.so)`.
    So vkd3d-proton (DX12) picked the **Intel HD 630 (anv)**, not the GTX 1060,
    and spins inside anv's vkBeginCommandBuffer (likely waiting on a sync object
    that never signals with FreeBSD i915kms). Both ICDs are installed
    (intel_icd, nvidia_icd); i915kms + nvidia are both loaded (Optimus laptop).
    Fix to test: launch options
    `VK_DRIVER_FILES=/usr/local/share/vulkan/icd.d/nvidia_icd.json VKD3D_FILTER_DEVICE_NAME="GTX 1060" %command%`.
    Status: diagnosed, fix not yet tested. If it works, consider making the
    launcher default to the NVIDIA ICD on hybrid machines.

30. **2026-12-10 03:40-03:50: Silent Hill f loads with NVIDIA forced (fixes 29), but slowly.**
    At 6 min elapsed: 25 min user CPU, 21 s system CPU, ~0 disk reads, so it is
    CPU-bound and kernel/ntsync overhead is small (~1.4%). Busy threads are UE
    "Background Worker #" (x5, ~70% CPU each). gdb samples of those workers:
    96 frames in libnvidia-gpucomp.so.1 + 54 in libnvidia-glvkspirv.so.1
    = NVIDIA compiling vkd3d-proton SPIR-V (UE5 PSO precompile).
    Why Linux is faster (hypothesis, needs checking): the game env has
    `STEAM_ENABLE_SHADER_CACHE_MANAGEMENT=0` and no `__GL_SHADER_DISK_CACHE_PATH`.
    So the NVIDIA cache goes to ~/.cache/nvidia/GLCache (292M, shared by all
    games), not shadercache/2947440/nvidiav1 (262M, unused), and Steam's
    fossilize_replay pre-compile of the downloaded fozpipelinesv6 (145M) does
    not feed this driver. steam.log: "Fossilize ERROR: Failed to create directory
    .../shader_cache_temp_dir_d3d11_64/...". Steam's webhelper sees only
    SwiftShader (no GPU under the Linuxulator), which may be why Steam turns
    cache management off.
    Next: time a second launch (warm GLCache); launcher patch: if
    STEAM_COMPAT_SHADER_PATH is set and __GL_SHADER_DISK_CACHE_PATH is not,
    set it to $STEAM_COMPAT_SHADER_PATH/nvidiav1 + __GL_SHADER_DISK_CACHE_SKIP_CLEANUP=1;
    check whether the Linux-driver cache (compat 580.196.07) is reusable by the
    FreeBSD driver.

31. **2026-12-10: launcher defaults for GPU choice + shader cache (patch-proton).**
    Findings: Steam's nvidiav1 cache for SHf (`steamapp_merged_shader_cache.bin`,
    280 MB) lives under GLCache/82b1595d.../c3ccdae58dbfd620; FreeBSD's driver
    writes under 54b8d035.../c3ccdae58dbfd620 (vkcube test). The .toc/.bin
    header carries that build hash (bytes 0x10-0x1f), so the Linux-built cache
    (compat libs 580.196.07) is NOT usable by the FreeBSD 580.196.07 driver.
    The Fossilize pipeline list (fozpipelinesv6, 145 MB) is driver-neutral.
    CachyOS already has opt-in `PROTON_LOCAL_SHADER_CACHE` (protonfixes
    setup_local_shader_cache: per-game nvidiav1/Mesa/AMD/DXVK/VKD3D caches, 10 GiB).
    Patch (first hunk of files/proton/patch-proton, module top level so it runs
    before Session copies os.environ and before the Vulkan probe in
    default_compat_config): on FreeBSD
      - VK_DRIVER_FILES=nvidia_icd.json when nvidia.ko is loaded and the user
        set no ICD (opt out PROTON_FREEBSD_ALL_GPUS=1);
      - PROTON_LOCAL_SHADER_CACHE=1 by default (opt out =0);
      - STEAM_COMPAT_SHADER_PATH falls back to $STEAM_COMPAT_DATA_PATH/shadercache
        (umu / Hearth).
    patch-proton regenerated from a pristine script (old hunk headers were stale).
    Status: block unit-tested (5 env cases); not yet tested on a game.
    Next: native fossilize_replay (ValveSoftware/Fossilize in ~/src/fossilize)
    to pre-compile fozpipelinesv6 with the FreeBSD driver into the same cache.

32. **2026-12-10: native Fossilize (record + replay) works on FreeBSD.**
    ValveSoftware/Fossilize 556da9ff in ~/src/fossilize; FreeBSD patch saved in
    `tools/fossilize/freebsd.patch` (+ README). Changes: _umtx_op futex,
    procctl PDEATHSIG, kinfo_proc child RSS, KERN_PROC_PATHNAME self path,
    libepoll-shim, system SPIR-V Tools, miniz stat64. Builds fossilize-replay,
    fossilize-list, libVkLayer_fossilize.so.
    Tested: vkcube recorded with the layer (VK_INSTANCE_LAYERS=VK_LAYER_fossilize;
    FOSSILIZE=1 only works for implicit layers), replayed in --master-process
    --progress mode into GLCache/54b8.../steamapp_shader_cache0.bin (FreeBSD
    driver). Robust mode + child memory stats OK.
    **Key finding**: Steam's SHf NVIDIA bucket (bucket.json VendorID 0x10de,
    vkd3d 3.1, descriptor buffer) needs bindless UBO layouts (1,000,000 UBOs
    per set, flags DESCRIPTOR_BUFFER); GTX 1060 limit is 90
    (maxDescriptorSetUpdateAfterBindUniformBuffers). Full replay: 5/7918
    graphics + 32/3976 compute usable, 1.1 s. So Steam pre-caching barely
    helps Pascal even on Linux; the win on this machine is the persistent
    per-game cache (item 31) + recording our own runs for after driver updates.
    The top-level steam_pipeline_cache.foz for SHf holds OptiScaler/dlssnr
    app infos, not vkd3d.
    Open: single-process replay hung once (use --master-process). Next: port
    graphics/fossilize; enable the layer in proton (record per game into
    <shadercache>/fozpipelinesv6) and replay after driver changes (Hearth).

33. **2026-12-10: recording on by default + Hearth replays after driver updates.**
    - patch-proton: when /usr/local/share/vulkan/implicit_layer.d/VkLayer_fossilize.json
      exists, set FOSSILIZE=1, FOSSILIZE_DUMP_PATH=<shadercache>/fozpipelinesv6/freebsd_pipeline_cache
      and FOSSILIZE_DUMP_PATH_READ_ONLY=<earlier recordings ;-joined> (layer
      splits on ";:"). Opt out PROTON_FREEBSD_NO_FOSSILIZE=1. Unit-tested (3 cases).
    - New port `graphics/fossilize` in the project (GH_TUPLE submodules,
      files/extra-patch-freebsd = tools/fossilize/freebsd.patch, tests off).
      Installs the layer as an implicit layer (enable env FOSSILIZE=1).
    - Hearth: hearth-runners::shaders + launch::precompile_shaders (see the
      hearth-launcher status file). Steam's own implicit layers in
      ~/.local/share/vulkan/implicit_layer.d/steamfossilize_*.json are Linux
      .so files; inactive unless ENABLE_VK_LAYER_VALVE_steam_fossilize_1 is set.
    Status: proton block + Hearth tested by unit tests; nothing tested on a
    game yet (needs the port and the new proton installed).
    2026-12-10 05:07: proton-cachyos package rebuilt as 11.0.20261015_1
    (PORTREVISION=1) with the new patch-proton (copied into the work-full
    tree, since post-patch had already run) and pkg-message listing the three
    FreeBSD defaults. Packaged proton script verified identical to the tested
    one. ~/src/packages/All/{proton-cachyos-11.0.20261015_1,fossilize-g20261210}.pkg

34. **2026-12-11: prefixes made outside Steam had no %TEMP% (installers fail with "error (3)").**
    Found while running FFXIV's `ffxivsetup.exe` in a fresh prefix: it
    stopped with "An error has occurred (3)" = ERROR_PATH_NOT_FOUND. The
    prefix had no `users/steamuser/AppData/Local/Temp`, Desktop, Documents,
    `windows/temp`, ProgramData, Fonts. Root cause: `files/install-release.sh`
    copied only files and symlinks from the release tarball, so the 194
    EMPTY folders of `files/share/default_pfx` were lost, and proton's
    `copy_pfx` (walks that template) never made them. Steam launches hid it
    (steam.exe creates the user folders); umu.exe/Hearth launches do not.
    Every Hearth-made prefix (~/.local/share/hearth/prefixes/197-200) has
    the same hole. Fix: install-release.sh now recreates every template
    folder; Makefile adds `@dir` plist lines for empty folders. Needs a
    re-stage + package (no recompile): see the user commands in chat.
    Existing prefixes: repaired by creating the folders (Hearth will do it
    on prefix prepare).
    2026-12-11 22:49: package rebuilt by restage only (no recompile):
    ~/src/packages/All/proton-cachyos-11.0.20261015_2.pkg (sha256
    e5910e8f...8a93). Verified: 52 `@dir` entries incl.
    default_pfx/.../AppData/Local/Temp and drive_c/windows/temp; staged
    template has users/steamuser. Hearth also repairs old prefixes
    (`repair_proton_prefix`).

35. **2026-12-14: FFXIV (Square Enix install, Hearth game 201) black screen = stack overflow in DXVK-NVAPI.**
    Log ~/steam-hearth-201-cachyos-11.0-20261015-slr.log (PROTON_LOG=+seh,+loaddll,+process,+module).
    Launcher chain is fine: ffxivboot.exe -> ffxivlauncher64.exe (WebView2 159.0.4402.55,
    login works) -> `889.530 pid 0820 S:\game\ffxiv_dx11.exe`. In the game's main thread
    0824, nvapi64.dll (DXVK-NVAPI, Proton-bundled) initialises, `890.307 <-NvAPI_SYS_GetDriverAndBranchVersion: OK`,
    then loops: LoadLibrary("gdi32.dll") -> `fixme:d3dkmt:NtGdiDdDDIQueryAdapterInfo type 48 not handled`
    (48 = KMTQAITYPE_KMD_DRIVER_VERSION) -> FreeLibrary, 2681 times, the stack
    pointer dropping 0x180 per round (real recursion), until
    `893.681:0820:0824:err:virtual:virtual_setup_exception stack overflow 2176 bytes ... (0x10000-0x11000-0x110000)`.
    After that the process stays alive, every thread asleep in ntsync_wait
    (procstat -k), window black. No signal in /var/log/messages.
    Hypothesis: DXVK-NVAPI retries/recurses when the KMD driver version query
    fails (Wine stub). Not FreeBSD-specific unless Linux win32u answers type 48 (check).
    Workaround: PROTON_DISABLE_NVAPI=1 set in Hearth's launch_configs.env for game 201
    (FFXIV uses no DLSS/Reflex). Status: workaround set, owner to test.
    Real fix candidates: implement KMTQAITYPE_KMD_DRIVER_VERSION in win32u d3dkmt.c,
    or find the recursion in dxvk-nvapi source (not on disk yet).
    2026-12-14 19:09 run with PROTON_DISABLE_NVAPI=1: no type-48 loop, no overflow.
    D3D11 device + swapchain created (1280x720, FIFO) at 1408.0, window
    "FINAL FANTASY XIV" mapped (X11 1280x720 at 2190,29 on the 2nd monitor),
    but dxvk-frame thread CPU 0:00.00 = nothing presented. dxvk-cache thread
    spun ~3 min at 99% (gdb: always in kevent under NtWaitForAlertByThreadId),
    wrote a 208 MB 9c457fc65bbca023.dxvk.bin, then went idle. Main thread
    (LWP 105292) waits in NtWaitForAlertByThreadId (SRW/CV/WaitOnAddress), no
    timeout. No err: lines from the game. winedbg attach fails (error 5).
    Next: A/B PROTON_USE_WINED3D=1 (rules out DXVK + Fossilize layer); if still
    black, PROTON_NO_NTSYNC=1.
    2026-12-14 19:15 run with PROTON_DISABLE_NVAPI=1 + PROTON_USE_WINED3D=1:
    **game works** (owner: marked working; ffxiv_dx11.exe running 17+ min).
    So the remaining black screen is on the DXVK/Vulkan side (DXVK itself,
    the Fossilize layer, or winevulkan on FreeBSD), not Wine sync. Hearth env
    for game 201 is now just those two vars (logging removed).
    Open follow-ups: (a) bisect DXVK hang: PROTON_FREEBSD_NO_FOSSILIZE=1 with
    DXVK; (b) NVAPI type-48 recursion: implement KMTQAITYPE_KMD_DRIVER_VERSION
    in win32u or find it in dxvk-nvapi. WineD3D is slower than DXVK.
    2026-12-14 ~19:40: DXVK black screen root cause located. gdb snapshot of the
    hung run: dxvk-shader-{l,n,h} and dxvk-cs threads all blocked in
    pthread_mutex_lock inside libnvidia-gpucomp.so.1 (two lock sites, called
    from libnvidia-glvkspirv), one more blocked in pthread_once at the same
    gpucomp function; no thread runs inside gpucomp, so nobody can release
    them. No Windows exceptions in the game. Fossilize off: still hangs.
    **Fix (tested by owner): DXVK_CONFIG="dxvk.numCompilerThreads = 1"** with
    PROTON_DISABLE_NVAPI=1, DXVK on: open world 50-80 fps, towns ~40 fps
    (WineD3D was 21). So NVIDIA 580's FreeBSD shader compiler deadlocks under
    concurrent compiles (FFXIV compiles thousands at load). Hearth env for 201
    = those two vars. Open: report/reduce to a small Vulkan repro for NVIDIA;
    decide whether proton should default it per game (protonfix) rather than
    globally (single thread slows first-load compiles in every game).

36. **2026-12-14: NVAPI registry query + PulseAudio for games (package _3).**
    Correction to 35: D3DKMT query type 48 is KMTQAITYPE_QUERYREGISTRY (enum
    counted exactly), not KMD_DRIVER_VERSION. dxvk-nvapi never calls D3DKMT
    (grepped its source, ~/src/debug-src/dxvk-nvapi); the caller is most likely
    the NVIDIA NGX (DLSS) loader in ffxiv_dx11.exe, which runs once NVAPI
    reports an NVIDIA GPU, looking for the driver store.
    - files/patch-dlls_win32u_d3dkmt.c: answer QUERYREGISTRY like Windows
      (STATUS_SUCCESS; driver store/image path C:\windows\system32 where Proton
      puts nvngx DLLs; BUFFER_OVERFLOW + needed size; FAIL for unknown values).
      Test tests/d3dkmt_queryregistry.c: installed Wine FAIL x4 (0xc0000002),
      patched tree PASS.
    - Audio: port was `--without-pulse` + patch making winepulse Neutral, so
      games used raw OSS. Now `--with-pulse`, LIB_DEPENDS audio/pulseaudio,
      patch moved to attic/removed-patches. tests/audio_driver_pick.c with
      +mmdevapi: installed -> `oss`; patched -> `pulse`; PULSE_SERVER pointing
      nowhere -> `oss` fallback. Work tree reconfigured with the port's
      CONFIGURE_ENV (config.h unchanged, incremental build).
    - PORTREVISION 3. Owner tests: FFXIV with NVAPI on; a game with sound
      problems (Road Trip) for audio.


37. **2026-12-14: Farlight 84 "crash at matchmaking" through Hearth = wineserver SIGSEGV.**
    Owner: Farlight from Hearth reaches the menu and the training ground, but
    main-mode matchmaking crashes the game; from Steam it works.
    /var/log/messages `21:02:50 pid 7111 (wineserver) ... signal 11`; core
    /var/coredumps/wineserver.7111.core (env: SteamGameId=1928420; the
    Dec 13 02:30 core is the same game). gdb: close_handle+120 <- req_close_handle,
    rdi (handle table) = NULL. Cause (server/handle.c, process.c): closing the
    last handle of a JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE job that contains the
    caller runs job_close_handle -> terminate_job -> the caller is killed ->
    close_process_handles() sets process->handles = NULL, then close_handle
    writes through it. Proton creates no such job (only start.exe), so the
    game/its protector does. Why only through Hearth is not proven yet;
    likely a different matchmaking error path (Hearth's steamclient) that
    tears down a job.
    Fix: files/patch-server_handle.c (return after the process's table is
    gone; entries already released, no double release). Upstreamable.
    Test tests/job_kill_on_close_self.c: installed Wine -> wineserver SIGSEGV
    21:36:40 at the same close_handle+120; patched -> child exits 0 (killed
    by its job, as on Windows), server alive, PASS. PORTREVISION 4.
    If matchmaking still fails from Hearth after this, the rest is in
    Hearth's steamclient (hearth-client layer; Hearth is on a break).
    Also 2026-12-14: owner reports Road Trip sound fixed by package _3
    (winepulse). FFXIV with NVAPI on (package _3) still does not load; no
    log yet (PROTON_LOG was off). Next: one run with NVAPI on and
    PROTON_LOG=+seh,+loaddll,+process.

38. **2026-12-15 23:49: Helldivers 2: EAC now fails earlier, 208 'Failed to get the process' path'.**
    EAC log: module downloaded (HTTP 200, 12 MB), `Starting Wine module mapping`
    04:50:15.463 -> `Launcher finished with: 208, 'Failed to get the process' path'`
    04:50:15.528. Before (items 22-24) it got past this to the network exchange
    and `Launch Error: 256`; EAC probably shipped a newer module. Proton log,
    module thread 0188:01a0: steps 2-8 all succeed, then
    `53237.691 Linux syscall 267 ... = 0x39 path "/proc/self/exe"` (57 bytes =
    .../x86_64-unix/wine, correct), then
    `53237.692 Linux syscall 262 ... = 0xfffffffffffffffe path "/proc/self/maps"`
    (stat -> ENOENT), plus `/proc/mounts` ENOENT, DMI, container markers, and
    `53237.699 NtUserFlashWindowEx` (error dialog). Cause: we emulate open()
    of /proc/self/{maps,exe,fd/N} but stat()/lstat()/newfstatat() fell through
    to the real FreeBSD call; /proc is not mounted for native processes ->
    ENOENT, impossible on Linux.
    Fix (builds, signal_x86_64.o compiled): linux_stat_virtual() handles
    /proc/self/{exe,fd/N} (follow -> real stat of the target; nofollow ->
    S_IFLNK), maps (0444, size 0), fd/ and /proc/self/ (dirs); new virtual
    `/proc/mounts` and `/proc/self/mounts` from getfsstat (real mount table,
    Linux format). PORTREVISION 5. Test: Helldivers 2 with
    `PROTON_LOG=+seh,+loaddll,+module`; expect no ENOENT on those paths and
    either a later EAC error or the game window.

39. **2026-12-16 00:33: Helldivers 2 with package _5: past 38, now 210 'Unexpected error. (#1)'.**
    38 confirmed: `55819.280 Linux syscall 262 ... = 0 path "/proc/self/maps"`;
    the module then reads the faked maps (68 KB) and calls sysconf through
    libc6-shim: `shim_sysconf_impl(4) is not implemented` (Linux _SC_OPEN_MAX),
    abort -> `55819.325 Exception 0x80000101 ... _thr_kill`, then
    `unimplemented Linux syscall 62 (0x1e2f, 0x9 ...)` (kill(7727, SIGKILL));
    /var/log/messages `00:33:17 pid 7727 (wine) ... signal 11`.
    Fixes: (a) files/eac-netfix.c exports sysconf/__sysconf@GLIBC_2.2.5:
    Linux _SC_* numbers (read from glibc bits/confname.h) translated to
    FreeBSD's sysconf, CLK_TCK passed to the shim, unknown -> EINVAL, never
    abort. Test tests/eac_netfix_sysconf.c PASS. (b) raw Linux kill (62) with
    Linux->FreeBSD signal numbers (linux_signo). PORTREVISION 6.
    Upstream: report sysconf(4) to libc6-shim.

40. **2026-12-16 00:50: Helldivers 2 with package _6: sysconf fixed, same 210, now ptrace.**
    No `shim_sysconf_impl` line any more (39 works). Next shim gap in the
    same module thread 0164:01a0, right after reading the faked maps:
    `shim_ptrace is not implemented` -> abort (`56864.049 Exception 0x80000101
    ... shim_ptrace_GLIBC_2_2_5+0x54`). The request number is not visible
    (shim aborts before any syscall).
    Fix: files/eac-netfix.c exports ptrace@GLIBC_2.2.5: TRACEME, PEEK/POKE
    (8-byte words via PT_IO), CONT/SINGLESTEP/DETACH (signal translated),
    KILL, ATTACH, SETOPTIONS accepted; anything else EIO (no abort). Each
    call logs `eac-netfix: ptrace(req=...)` to stderr = Proton log, so the
    next run shows EAC's actual requests. Test tests/eac_netfix_ptrace.c PASS.
    PORTREVISION 7. Upstream: libc6-shim has no ptrace at all.

41. **2026-12-16 01:17: Helldivers 2 with package _7: ptrace fixed; next = raise(SIGSTOP) in a TRACEME child.**
    Log: `eac-netfix: ptrace(req=0, pid=0 ...) = 0` (PTRACE_TRACEME, works)
    then `Assertion failed: (sig != -1), function shim_raise_impl` and the
    parent's raw `Linux syscall 62 (0x5236, 0x9)` x2. So EAC's anti-debug
    check: fork; child TRACEME + raise(SIGSTOP); parent waitpid()s for the
    stop, then kills the child. Three gaps:
    (a) libc6-shim's linux_to_freebsd_signo maps only signals with equal
        numbers (SIGSTOP/SIGCHLD/SIGUSR1... cases are commented out in
        src/libc/signal.c) and asserts on the rest -> raise(19) aborted.
    (b) shim waitpid/wait4 pass FreeBSD's status through: a stopped child
        reports 0x117f (FreeBSD SIGSTOP 17 = Linux SIGCHLD).
    (c) **FreeBSD kernel difference**: SIGKILL to a traced, already-stopped
        process does nothing until the tracer resumes it (kern_sig.c
        tdsendsignal: "If traced process is already stopped, then no further
        action is necessary"); Linux kills at once. Native test: after
        kill(child, SIGKILL) the parent's waitpid() hangs forever.
    Fixes: eac-netfix.c raise/kill/waitpid/wait4/wait@GLIBC_2.2.5 with a full
    Linux<->FreeBSD signal table and wait-status translation; kill(SIGKILL)
    tries PT_KILL first (also in ntdll's raw syscall 62). Test
    tests/eac_netfix_traceme.c (the whole handshake, Linux numbers): stop
    status 0x137f, PEEKDATA ok, kill status 0x9, PASS. PORTREVISION 8.

42. **2026-12-16 01:40: Helldivers 2 with package _8: handshake passes; raw ptrace(PTRACE_SYSCALL) refused.**
    No assertion any more (41 works): `eac-netfix: ptrace(req=0 ...) = 0`,
    then the parent `ptrace(req=0x4200, pid=77873, data=0x11)`
    (SETOPTIONS TRACESYSGOOD|TRACEEXIT), then a **raw** syscall
    `59825.764 Linux syscall 101 (0x18, 0x13031, 0, 0) = -1` (PTRACE_SYSCALL),
    then kill(child, 9) x2 and 210. Cause: ntdll's raw 101 was the Dec 6 stub
    (TRACEME only, else EPERM).
    Fix: raw 101 forwards to `eac_netfix_ptrace_raw` in libeac-netfix.so
    (dlsym), sharing one translation with the libc ptrace. Added there:
    PTRACE_SYSCALL -> PT_SYSCALL; GETREGS/SETREGS (FreeBSD struct reg <->
    Linux user_regs_struct, orig_rax from PT_LWPINFO pl_syscall_code, rax
    -ENOSYS at entry); GETSIGINFO; GETEVENTMSG; SETOPTIONS remembered per
    pid; wait4 reports a syscall stop as Linux (SIGTRAP|0x80) with
    TRACESYSGOOD; wait4 logs every stop/kill of a child
    (`eac-netfix: wait4(...)`). Test tests/eac_netfix_traceme.c extended:
    syscall stop 0x857f, orig_rax = SYS_getpid, rax -38, PASS.
    Open: orig_rax is the FreeBSD syscall number; if EAC compares it with a
    Linux number, the wait4/ptrace log lines will show it. PORTREVISION 9.

43. **2026-12-18 22:46: ELDEN RING (1245620, EAC) and Helldivers 2: 210 'Unexpected error. (#1)' on package _9 = raw wait4.**
    ELDEN RING installed by Hearth uses the same EAC (EOS, linux64 module)
    and fails exactly like Helldivers 2 (owner: both still fail). Run
    through `PROTON_LOG=+seh,+loaddll,+process hearth launch 1245620`
    (log lands in `$XDG_RUNTIME_DIR/hearth-steamclient-home/`, Hearth's
    game HOME). stderr: TRACEME = 0, wait4 -> 0x137f, SETOPTIONS 0x11 = 0,
    PTRACE_SYSCALL (0x18) = 0 — so 41/42 work — then nothing from
    eac-netfix, and in the module thread 0150:018c
    `warn:seh:linux_syscall_emulate unimplemented Linux syscall 61
    (0x16429, 0xfcf2bc, 0x1, 0, 0, ...)` x2: a **raw** wait4(child,
    &status, WNOHANG, NULL) polling for the syscall stop; ntdll returned
    an error and EAC gave up with 210 at 03:46:50:157 (EAC log time).
    Fix: libeac-netfix.so exports `eac_netfix_wait4_raw` (same
    translation as the libc wait4: Linux option bits, Linux stop status,
    SIGTRAP|0x80 with TRACESYSGOOD; returns -errno); ntdll's syscall 61
    forwards to it (dlsym, like 101). tests/eac_netfix_traceme.c now polls
    the syscall stop with the raw wait4 (0x857f) and checks -ECHILD after
    reaping: PASS. PORTREVISION 10.
    Open (from 42): GETREGS orig_rax is the FreeBSD syscall number (test:
    20 for getpid, Linux 39). If EAC checks it, the next run shows a
    GETREGS (req 0xc) then 210 again.

44. **2026-12-18 23:43: ELDEN RING on package _10: raw wait4 works; next = PTRACE_GETREGSET.**
    Owner's run (Hearth log 1826.log): `wait4(95302) -> status 0x857f
    (FreeBSD 0x57f, syscall 477)` (43 works: EAC gets its syscall stop),
    then `ptrace(req=0x4204, pid=95302, addr=0x1, data=0xfcf2f8) = -1
    errno=5`: PTRACE_GETREGSET NT_PRSTATUS (iovec) was not mapped -> 210.
    Note the stop was FreeBSD syscall 477 (mmap; Linux 9).
    Fix: eac-netfix GETREGSET/SETREGSET for NT_PRSTATUS (Linux
    user_regs_struct via the GETREGS code, iov_len cut to 216) and
    NT_PRFPREG (FreeBSD struct fpreg = the same 512-byte FXSAVE area);
    other note types EINVAL. orig_rax now carries the **Linux** syscall
    number (small FreeBSD->Linux table: mmap 477->9, getpid 20->39, ...).
    Each GETREGSET logs `eac-netfix: GETREGSET pid N orig_rax rax rip rdi`.
    Test tests/eac_netfix_traceme.c: orig_rax 39, regset 216, fp 512,
    XSTATE -1: PASS. PORTREVISION 11.
    Watch: the child's syscall stop is whatever the child's own code path
    makes first on FreeBSD (here mmap from the shim/handler), not
    necessarily what EAC's code issued on Linux; if EAC checks the number
    or rip, the GETREGSET line shows what it saw.

45. **2026-12-19 00:46: ELDEN RING + Helldivers 2 on package _11: GETREGSET works; the forked child's raw Linux syscalls run as FreeBSD syscalls.**
    Owner: same 210 '(#1)', but the EAC step ran much faster. Both games
    show the same sequence (Hearth logs 1826.log, 119.log):
    `GETREGSET pid 20214 orig_rax 9 rax -38` (44 works), then the child's
    entry `orig_rax 319 rax -38 rip 0x29981f98e rdi 0xfcf54c` (Linux
    memfd_create from EAC code) and its exit `rax 22`, then
    PTRACE_CONT (0x7) and one more stop: `status 0x857f (FreeBSD 0x57f,
    syscall 1)`. Two causes:
    (a) winesud settings are per thread and were not copied on fork, so the
    child's raw Linux syscalls reached the FreeBSD kernel: 319 ran FreeBSD
    (COMPAT6) aio_write -> EINVAL 22; Linux write (1) ran FreeBSD exit (1).
    (b) FreeBSD's PT_SYSCALL bit stays in the event mask after
    PT_CONTINUE (sys_process.c), Linux PTRACE_CONT ends syscall stops, so
    EAC got a stop it did not ask for.
    Fix: winesud.ko `winesud_fork()` (process_fork event) copies the
    forking thread's settings to the child's thread (exec still drops
    them); winesud_test 6 checks a forked child gets SIGSYS (fails on the
    old module, as it should). libeac-netfix.so: PTRACE_CONT/STEP/DETACH clear
    PTRACE_SYSCALL from the event mask; wait4 hides what the emulation adds
    (SIGSYS stop with si_code 2, the blocked call's exit, the handler's own
    syscalls) and shows the handler's sigreturn exit as the Linux call's
    exit; GETREGS reports the Linux number for a blocked call (winesud
    reports code = SYS_MAXSYSCALL, rax still the number) and r10 from the
    rcx slot at syscall stops (FreeBSD fast-syscall parks it there). New
    test tests/eac_netfix_linuxchild.c: PASS with the new library, FAIL with
    _11 (shows 0x1f7f SIGSYS stop, orig_rax 603, a stop after CONT).
    PORTREVISION 12. Needs: install _12 and reload winesud.ko.

46. **2026-12-19 07:55: ELDEN RING on package _12 + new winesud.ko: the child now runs; next = the exec event.**
    Owner: EAC logo loads fast now, still 210 '(#1)'. Hearth 1826.log:
    `orig_rax 319 ... rip 0x2947fb98e` entry, `Linux syscall 319 emulated
    (SIGSYS stop hidden)`, exit `orig_rax 319 rax 4` (a real memfd, 45
    works), PTRACE_CONT, then hidden Linux write (1), fcntl (72),
    readlinkat (267): the child writes a program into the memfd, seals it,
    finds its path, and execs it. Then `wait4 -> status 0x857f (FreeBSD
    0x57f, syscall 59)` and 210 at 12:55:45:903 (EAC log).
    Cause: FreeBSD stops a traced process once after a successful exec,
    flagged PL_FLAG_EXEC|PL_FLAG_SCX (subr_syscall.c syscallret; the extra
    Linux-style stop is only made when the tracer is a Linux process). Our
    wait4 called it a syscall stop. EAC set PTRACE_O_TRACEEXEC (0x10), so
    Linux reports `SIGTRAP | PTRACE_EVENT_EXEC << 8` = 0x4057f there.
    Fix (libeac-netfix.so): exec stop -> 0x4057f (0x57f without
    TRACEEXEC), GETEVENTMSG = pid, PTRACE_SYSCALL from the exec event fakes
    Linux's following execve-exit stop (orig_rax 59, rax 0); after the exec
    the tracee is a Linuxulator process (kern.proc.sv_name "Linux ELF64"),
    so its syscall numbers are shown as they are (no FreeBSD->Linux table).
    The exec'd path and ABI are logged (`eac-netfix: pid N exec'd ...`).
    tests/eac_netfix_linuxchild.c extended (exec of /compat/linux/bin/true):
    PASS on the new library, FAIL on _12. PORTREVISION 13.

47. **2026-12-19 12:28: ELDEN RING on package _13: the exec event works; EAC stops right after PTRACE_GETSIGINFO.**
    Log `~/.local/state/hearth/logs/1826.log`: `pid 55082 exec'd .../x86_64-unix/wine (FreeBSD ABI)`, status 0x4057f,
    then `ptrace(req=0x4202)` is the last call; EAC 210 100 ms later (17:28:13:472 -> :570). Correction to 45/46: the
    child re-execs Wine (likely the readlinkat of /proc/self/exe), not a Linux helper ELF. Hypothesis: GETSIGINFO
    (`eac-netfix.c:574`) returns the FreeBSD si_code; Linux gives si_code 0x405 at an exec event and 0x85 at a syscall
    stop. Next: Linux siginfo per stop kind + a test in eac_netfix_linuxchild.c; log the exec argv (KERN_PROC_ARGS).
    HD2 not rerun since _11. Pick-up notes: `launcher/docs/eac-pickup.md`.

48. **2026-12-21: Linux siginfo at ptrace stops (package _14); ER rerun of 12-20 confirms 47.**
    ER run 2026-12-20 19:16 on _13 (`1826.log`): identical to 47, the last call is
    `ptrace(req=0x4202, pid=7080, ..., data=0xfcebf0)` after `status 0x4057f`, EAC 210
    52 ms after `Starting Wine module mapping` (00:17:00:434 -> :486).
    GETSIGINFO gave si_code 0x80 (SI_KERNEL) and si_pid 0 at every stop. Linux
    (kernel/ptrace.c ptrace_do_notify): syscall stop si_code 0x85 (SIGTRAP|0x80 with
    TRACESYSGOOD), exec event 0x405 (SIGTRAP|PTRACE_EVENT_EXEC<<8 with TRACEEXEC),
    si_pid/si_uid = the tracee; raise(SIGSTOP) = tgkill, si_code SI_TKILL (-6).
    Fix (`files/eac-netfix.c` linux_siginfo, linux_si_code): Linux siginfo per stop kind
    from the tracked state; FreeBSD si_code SI_USER/QUEUE/TIMER/MESGQ/ASYNCIO/LWP/KERNEL
    mapped to Linux; a stop with a blank FreeBSD sender (seen for the child's own
    thr_kill SIGSTOP) is reported as SI_TKILL from the tracee. Each call logs
    `eac-netfix: GETSIGINFO pid N -> signo S code C pid P`. The exec event also logs
    the argv (KERN_PROC_ARGS), to see what EAC's child re-execs Wine with.
    Test `tests/eac_netfix_linuxchild.c` now checks GETSIGINFO at the SIGSTOP, syscall,
    exec and execve-exit stops: installed _13 FAIL (code 0x80, pid 0), new PASS;
    traceme/ptrace/sysconf tests PASS. PORTREVISION 14. Owner to test (ER + HD2).
    Phased plan and owner test list: `GAMING-BACKEND-PLAN.md`.
    Also found: Marvel Rivals installed build 27311822 < Steam 27467679 (update first);
    hostname `abyssbsd` does not resolve (`err:winediag:getaddrinfo` x5 in its log).

49. **2026-12-21 21:51 / 21:53: ELDEN RING + HELLDIVERS 2 on _14: siginfo now Linux's, still 210; the child is the game.**
    Both runs stop at the same place (HD2 confirmed equal to ER). New lines:
    `pid 15759 argv: /mnt/.../ELDEN RING/Game/eldenring.exe S:\...\eldenring.exe` (HD2:
    `.../bin/helldivers2.exe S:\...\helldivers2.exe --bundle-dir data --release`), then
    `GETSIGINFO ... signo 5 code 0x405 pid 15759`, then no further ptrace/wait4 call; EAC 210
    ~220 ms after `Starting Wine module mapping` (ER 02:51:26:300 -> :523, HD2 02:53:49:019 -> :241).
    So EAC's forked child re-execs Wine (`readlinkat` of /proc/self/exe) **to run the game
    itself under EAC's trace**; 47's siginfo was not the failing check. The next step is not a
    ptrace call: a raw Linux syscall (WARN_(seh), invisible without +seh) or a libc6-shim call.
    Likely candidates, all missing for a pid other than ours in linux_virtual_file /
    linux_readlink_proc: readlink `/proc/<child>/exe`, `/proc/<child>/maps`, `/proc/<child>/mem`,
    `/proc/<child>/stat`, and raw process_vm_readv (310). Not patched yet: need one run with
    `PROTON_LOG=+seh,+process` (Hearth per-game env) to see which.
    Hearth fix: launches through Hearth's Steam client set PROTON_LOG_DIR to the real home
    (logs were lost in the temporary game home; game-issues.md row).
    Correction to the owner's list: Strinova (ACE: `PM/Binaries/Win64/AntiCheatExpert/ACE-*.sys`)
    and Infinity Nikki use Tencent ACE, Farlight 84 NetEase; none of the working games is EAC.
    Those protectors run as Windows code inside Wine; EAC's Proton path is different: it runs a
    Linux module with a Linux-native ptrace handshake, which is why only EAC games hit this.

50. **2026-12-21 22:52: ELDEN RING on _14 with PROTON_LOG=+seh,+process (via Hearth's new launch settings): the failing check is readlink /proc/<child>/exe.**
    `~/steam-1245620-cachyos-11.0-20261015-slr.log` (now in the real home: PROTON_LOG_DIR fix).
    Sequence (thread 015c:0198, 97711.027): child readlinkat `/proc/self/exe` = 0x39 (57 bytes =
    `/usr/local/proton-cachyos/files/lib/wine/x86_64-unix/wine`), execs it with the game's argv;
    parent: exec event, GETSIGINFO (0x405), then **`Linux syscall 267 ... = -2 path "/proc/29338/exe"`**
    (ENOENT: linux_readlink_proc only knew /proc/self), then `Linux syscall 62 (0x729a, 9)` = kills the
    child, DMI/container probes, EAC 210 at 03:53:40:123. Every other path EAC touched was answered
    (own pid 0x7260 maps/status, parent 0x71a1 comm/cmdline/status, DMI, /proc/mounts).
    Fix (ntdll signal_x86_64.c): pid_exe_path() = KERN_PROC_PATHNAME of that pid; readlink of
    `/proc/<other pid>/exe` returns it (ENOENT + WARN if the process is gone). Object compiles;
    no unit test (lives in ntdll's SIGSYS path); verified by the next game run. PORTREVISION 15.

51. **2026-12-21 23:59: ELDEN RING on _15: /proc/<child>/exe passes; next = stat /proc/<child>/maps.**
    Log (`~/steam-1245620-*.log`, 101639.288): `Linux syscall 267 ... = 0x39 path "/proc/34955/exe"`
    (twice, the _15 fix works), then `Linux syscall 262 ... = -2 path "/proc/34955/maps"` (ENOENT),
    `kill(0x888b, 9)`, EAC 210 (04:59:08:149). /proc is not mounted on FreeBSD; linprocfs is at
    /compat/linux/proc (Proton needs it anyway) and has Linux-format files for native processes.
    Fix (ntdll, PORTREVISION 16), all for a pid other than ours:
    - `/proc/<pid>/maps` open: built like our own maps (KERN_PROC_VMMAP of that pid, same lib_c
      rewrite); stat: regular file size 0; `/proc/<pid>` stat: directory; gone process: ENOENT.
    - `/proc/<pid>/exe` open (the binary) and stat (link with nofollow, else the binary).
    - any other `/proc/<pid>/X` -> `/compat/linux/proc/<pid>/X` (open and stat) instead of ENOENT.
    - raw process_vm_readv/writev (310/311): iovec copy through `/compat/linux/proc/<pid>/mem`
      pread/pwrite (Linux partial-copy rules; ESRCH/EFAULT), expected right after the maps read.
    Checked natively (scratchpad pvm.c): linprocfs mem read of a child, child VMMAP and
    KERN_PROC_PATHNAME all work as the normal user. Object compiles; game test pending.

52. **2026-12-22 01:35: ELDEN RING on _16: maps/exe pass, EAC breakpoints the child at its entry point, then rejects the child's maps (no glibc).**
    Log 107445.822: `/proc/30611/exe` = 0x39 (x2), stat+open `/proc/30611/maps` (618 bytes),
    PEEKDATA 0x240000000.. (ELF header of the wine binary; e_entry 0x240000d68), POKEDATA
    `...cc` (int3) at the entry, CONT, wait4 -> 0x57f (SIGTRAP), GETREGSET rip 0x240000d69
    orig_rax -1 (Linux-exact), SETREGSET, POKEDATA original `...55` back, then stat+open
    `/proc/30611/maps` again (2018 bytes, all startup libs mapped) x2, `kill(child, 9)`, 210.
    Reading: at the program's entry point Linux has glibc mapped and EAC looks for it in the
    child's maps (as in its own process, PLAN 11-14: find libc, call its dlopen). A fresh
    FreeBSD Wine has only libc.so.7 (shown as lib_c.so.7 on purpose) and our stand-in is not
    loaded there (ntdll loads it only in the bootstrapper). The child's exec goes through
    glibc's execve (libc6-shim), not a raw syscall (no syscall 59 in the log).
    Fix (package _17):
    - `files/eac-libc.map`: the stand-in's exports only as `@@GLIBC_2.2.5`, so FreeBSD code
      (dlopen@FBSD_1.0) never binds to them; EAC's own ELF lookup is by name.
    - `eac-netfix.c`: execve/execv/execvp/fexecve@GLIBC_2.2.5; when the target is our own
      executable (KERN_PROC_PATHNAME, or F_KINFO for fexecve), prepend
      `LD_PRELOAD=<eac-glibc>/libc.so.6`; other execs unchanged; logs `re-exec of our own binary`.
    Test `tests/eac_netfix_exec.c`: re-exec'd child has the stand-in mapped, FreeBSD dlopen
    semantics intact (RTLD_NOLOAD of libm = NULL), dlopen@GLIBC_2.2.5 findable; another
    program's exec untouched: PASS; on installed _16: FAIL (no execve export). Old netfix tests
    PASS. Expected next gap: EAC calls the stand-in's dlopen inside the child (ptrace-driven) to
    load its module there; the child is a fresh Wine without winesud set up yet.

53. **2026-12-22 02:32: ELDEN RING on _17: preload works, EAC injects into the child; child dies of SIGSYS -> 210 '(#2) (0)'.**
    New error code (owner: "[#2] [0]"). Log: `re-exec of our own binary: LD_PRELOAD=.../eac-glibc/libc.so.6`,
    breakpoint at entry as in 52, then PEEKDATA of the stand-in's ELF in the child (base 0x2654b6000:
    header, phdrs, .dynamic, symbol names = finding dlopen), POKEDATA of a parameter block on the
    child's stack (deployment id, `/mnt/tank/.../ELDEN RING/Game/eldenring.exe`), GETREGSET 1 and 2
    (FP), POKEDATA **9** at 0x26291d048 (fake return address: the ptrace "call a function in the
    tracee" pattern), SETREGSET, CONT -> `status 0x1f7f` (Linux SIGSYS 31 = FreeBSD 12), CONT with
    the signal -> `0x9f` killed by SIGSYS -> 210 (#2).
    Reading: EAC called the stand-in's dlopen in the child; the module's init made raw Linux
    syscalls, and winesud is off after exec (winesud_onexec_old), so FreeBSD rejected one (nosys).
    Kernbase sets WINE_HACK_NATIVE_SYSCALLS=1 for the bootstrapper (process.c:819), inherited by the
    game child, so ntdll's emulator comes up later in it ("EOS EAC bootstrapper will start the game
    process directly without using WINAPI").
    Fix (package _18), `files/eac-libc.c` child mode: on dlopen of /proc/.../fd/N with no hooks set,
    winesud on for that thread (selector 0, all mapped PF_X segments allowed, merged to <= 7) + a
    SIGSYS handler: trap from a FreeBSD file mapping (VMMAP vnode with a path) -> allow it and retry
    (rip -= 2), list full -> run it natively; trap from the module -> Linux emulation (file I/O with
    flag/stat translation, /proc -> linprocfs, mmap family, clocks, ids, futex WAIT/WAKE via umtx,
    getrandom, memfd_create, exit), each logged `eac-libc child: Linux syscall N ... = r`. Module code
    ranges are kept and handed to ntdll in eac_set_hooks. netfix logs SETREGSET (rip/rsp/rax/rdi/
    rsi/rdx) and signal stops (rip, si_code, trapno).
    Test `tests/eac_child_mode.c` (memfd module with raw Linux getpid/write/clock_gettime/gettid):
    PASS; on the installed _17 stand-in the process exits with status 2 (raw Linux write(2, ...) ran
    as FreeBSD exit(2)). Exec and all netfix tests PASS.

54. **2026-12-22 15:37: ELDEN RING on _18: module loads in the game child; EAC says "Debugger has been detected please unload it and try again".**
    Child mode works: `eac-libc child: Linux syscall handling on for the module (7 allowed ranges)`,
    `dlopen(/proc/self/fd/3, 0x1) = 0xfc310209c08`, then EAC's ptrace calls (SETREGSET rip
    0x265664200 = dlsym, then rip 0x267f15d4c rsi 0x328 = the module's init). The init made:
    clock_gettime x3, getpid (39) = 25744, getppid (110) = 25453 (the bootstrapper, its tracer),
    then **two openat = -2 (ENOENT)**, then returned to the fake address 9 (SIGSEGV at rip 0x9, the
    normal end of a ptrace call). The bootstrapper read the result (PEEKDATA = 256), killed the child
    (kill 9) and showed "debugger detected".
    Reading: the two paths are /proc files that linprocfs lacks for a native process (it has no
    `comm`; its `status` has no real TracerPid), most likely the tracer check (status/comm of self
    or of the parent). _18 did not log the paths.
    Fix (package _19), `files/eac-libc.c` child mode: /proc/<pid|self>/{status,comm,cmdline} faked
    from kinfo_proc (TracerPid = ki_tracer, the real tracer, as Linux shows; State "t (tracing
    stop)" for stopped processes; ENOENT when the process is gone), served as a memfd for open/openat
    and as a 0444 file for stat; every path-taking child call now logs its path. Also in _19 (staged
    since _18): wait4/kill/ptrace forwarded to netfix, uname answering Linux 6.12.0.
    Test `tests/eac_child_mode.c` (module opens /proc/self/comm and status raw): PASS.
    Status: _19 building; test = ELDEN RING with PROTON_LOG=+seh,+process. If it still says
    debugger, the `path` on the child's openat lines names the file EAC wanted.
55. **2026-12-22 16:36: ELDEN RING on _19: debugger check passes; module aborts in libc6-shim's memfd_create -> 210 '(#2) (0)' again.**
    The module's init (child mode) now reads `/proc/51345/comm`, `/proc/51345/cmdline`,
    `/proc/51345/status` (51345 = its parent/tracer, the bootstrapper): all open (faked, PLAN 54),
    no "debugger" message. Then `/proc/self/maps` (open+close), stat+read `/proc/mounts` (3251
    bytes), then `/sys/devices/virtual/dmi/id/board_name` and `product_name` = -2 (only
    /sys/class/dmi/id was handled, in ntdll), then `shim_memfd_create is not implemented` (backtrace
    from the module, `x+0x6a539`) and SIGABRT (status 0x67f) -> 210 (#2).
    Cause: libc6-shim's memfd_create@GLIBC_2.27 is a stub that prints and aborts (objdump:
    fprintf, backtrace, abort); the module calls glibc memfd_create here (the bootstrapper's child
    used raw syscall 319, PLAN 45).
    Fix (package _20): the stand-in (`files/eac-libc.c`, preloaded in the child) exports
    `memfd_create@GLIBC_2.27` (new GLIBC_2.27 node in eac-libc.map) -> FreeBSD memfd_create@FBSD_1.6,
    flags & 7 (CLOEXEC/ALLOW_SEALING/HUGETLB are equal; Linux 6.3's NOEXEC_SEAL/EXEC dropped);
    child mode serves /sys/class/dmi/id/* and /sys/devices/virtual/dmi/id/* from kenv smbios.*
    (root-only serials EACCES, like Linux); ntdll's linux_virtual_file accepts the
    /sys/devices/virtual/dmi/id/ path too. Test `tests/eac_child_mode.c`: dmi product_name =
    "Predator G3-571" (kenv), memfd_create@GLIBC_2.27 gives a CLOEXEC fd: PASS.
    Watch next: other libc6-shim stubs the module may call (grep the log for "is not implemented").
56. **2026-12-22 18:04: ELDEN RING on _20: memfd_create and DMI pass; libc6-shim's mmap asserts -> 210 '(#2) (0)'.**
    DMI reads now return data (board_name 11 bytes, product_name 16), no memfd abort. Next:
    `Assertion failed: ((linux_flags & KNOWN_LINUX_MMAP_FLAGS) == linux_flags), function
    shim_mmap64_impl` -> SIGABRT (0x67f). The module's import list (new log line, 216 symbols;
    cut at 512 chars by say(), now 1200) compared with the shim: the shim's whole glibc 2.33 stat
    family (stat/lstat/fstat/fstatat and the 64 names) and statx are 84-byte "print, backtrace,
    abort" stubs, as are libstdc++'s locale internals (__strtof_l, __strcoll_l, __towlower_l,
    __iswctype_l, __nl_langinfo_l, __wcsftime_l), __wmemmove_chk/__wmemset_chk/__mbsnrtowcs_chk,
    bindtextdomain, dgettext. The module imports fstat64 and all of those.
    Fix (package _21), `files/eac-libc.c`: replacements under *hidden* glibc versions (`.symver x,
    name@GLIBC_x`, one @) so only glibc-versioned requests (the module) bind to them and FreeBSD
    code, including the stand-in's own mmap/stat calls, keeps FreeBSD's: mmap/mmap64 (Linux flags,
    hints like NORESERVE/POPULATE/STACK/HUGETLB dropped), stat family 2.33 (Linux struct stat,
    /proc and /sys paths as in child mode), the locale functions on the process ("C") locale,
    gettext returning the text. errno written as the Linux number (the shim's __errno_location is
    FreeBSD's errno, untranslated). eac-libc.map: nodes GLIBC_2.3/2.4/2.33, names listed.
    Test `tests/eac_child_mode.c`: mmap with NORESERVE|POPULATE, fstat64 Linux st_size, stat ENOENT,
    dgettext: PASS. Not covered: statx@GLIBC_2.28 (not in the visible imports).
57. **2026-12-22 19:17: ELDEN RING on _21: module runs its checks for ~40 s; libc6-shim asserts on a scheduling policy -> 210 '(#2) (0)'.**
    Child mode now gets far: /proc/self/maps read 5 times, stat of
    `EasyAntiCheat/Certificates/base.bin` and `Game/eldenring.exe`, then the bootstrapper polls
    (9720 wait4 + nanosleep pairs) while the module works, then `Assertion failed: (0), function
    linux_to_native_sched_policy, file src/libc/sched.c, line 34` -> SIGABRT. The shim maps only
    Linux policies 0-2 (objdump: `cmp $0x3; jae -> __assert`) in sched_get_priority_max/min,
    pthread_setschedparam/getschedparam, pthread_attr_set/getschedpolicy; the module uses
    SCHED_BATCH 3 / SCHED_IDLE 5. The full import list (216 symbols, now unclipped) also has
    8 more 84-byte abort stubs: __strtod_l, strtold_l, __towupper_l, __wcscoll_l, __wcsxfrm_l,
    __wmemcpy_chk, __mbsrtowcs_chk, bind_textdomain_codeset.
    Fix (package _22), `files/eac-libc.c`: those 8 as in PLAN 56; sched_get_priority_max/min with
    Linux ranges (FIFO/RR 1-99, OTHER/BATCH/IDLE 0); pthread_setschedparam and
    pthread_attr_setschedpolicy map BATCH/IDLE to SCHED_OTHER (Linux: lower-priority normal
    threads) and call the shim's own function, found by path among loaded objects (the shim is
    the module's local dependency in the child, so RTLD_NEXT misses it).
    Test `tests/eac_child_mode.c` (also under c6-shim-env): max(IDLE)=0, min(FIFO)=1,
    setschedparam IDLE = 0 through the shim, BATCH with priority 1 = EINVAL: PASS.
    Next suspects (shim functions that assert on unknown input and are imported): open/fopen
    flags, mmap (now ours), readlink, realpath, opendir, connect/send/recv, getaddrinfo,
    getauxval, __newlocale/setlocale, pthread_mutex*.
58. **2026-12-22 20:00: libc6-shim pre-check of the EAC module's imports; Wine thread priorities on FreeBSD.**
    Shim source read (shkhln/libc6-shim master, commit 2e3a804): functions the module imports that
    assert on Linux input: getauxval (only AT_SYSINFO_EHDR, src/main.c), open (KNOWN_LINUX_OPEN_FLAGS
    lacks O_NOFOLLOW/O_NOATIME/O_PATH/O_SYNC/O_DSYNC/O_DIRECT/O_ASYNC), getaddrinfo (AI flags 0x01-0x20
    only; family other than UNSPEC/INET/INET6 -> assert(0)), connect (INET/INET6 length must be
    exactly 16/28), send/recv (no MSG_MORE/MSG_CONFIRM), __newlocale (only "C"), fopen (only two
    special paths), glob, fcntl F_GETLK/F_SETOWN. Also noted: the shim's connect returned FreeBSD
    errno 61 instead of Linux 111 in our test.
    Fix (package _23), `files/eac-libc.c`: getauxval answered fully (PHDR/PHENT/PHNUM/BASE/ENTRY via
    elf_aux_info, PAGESZ, ids, PLATFORM, HWCAP = CPUID(1).EDX as Linux x86, CLKTCK 100, SECURE,
    RANDOM, HWCAP2 0, MINSIGSTKSZ); open with flags outside the shim's set done here (lnx_oflags +
    O_PATH, /proc fakes), else the shim; getaddrinfo drops unknown AI flags (AI_NUMERICSERV checked
    here) and returns EAI_FAMILY for other families; connect clamps INET/INET6/UNIX lengths;
    send/recv drop hint flags. Test (`tests/eac_child_mode.c` under c6-shim-env): all return: PASS.
    Thread priorities (roadmap item 6, G4.2): wineserver's apply_thread_priority was a no-op on
    FreeBSD. New FreeBSD branch in `server/thread.c`: threads at NT priority >= 15 (TIME_CRITICAL,
    realtime class: audio mixers) get rtprio REALTIME 31..15 via rtprio_thread on their lwpid,
    others go back to timeshare; enabled when the startup self-test succeeds (root, or group
    realtime + mac_priority: both true here), WINE_FREEBSD_RTPRIO=0 turns it off. Checked:
    thread.o compiles; a user process here can set another thread to realtime 31 and back.
    Risk: a game that busy-spins a TIME_CRITICAL thread keeps one CPU; the opt-out covers it.
    DLSS: the GTX 1060 (Pascal) has no tensor cores; DLSS needs RTX (Turing+) on every OS, and the
    driver does not offer VK_NVX_binary_import / VK_NVX_image_view_handle on it. Pieces for a
    future RTX card on FreeBSD: linux-nvidia-libs-580 has libnvidia-ngx.so; nvngx.dll/_nvngx.dll
    (shipped in the Linux .run under nvidia/wine) are missing from the FreeBSD packages.
59. **2026-12-22 21:39: ELDEN RING on _23: EAC SUCCEEDS ("301, Easy Anti-Cheat successfully loaded in-game"); the game process then hangs with no window.**
    anticheatlauncher.log 02:39:40: `Launcher finished with: 301, 'Easy Anti-Cheat successfully
    loaded in-game'`, `Successfully initialized the Easy Anti-Cheat module, waiting for game window
    to become visible`, bootstrapper `Terminating with: 0`. First full EAC pass on FreeBSD.
    In the netfix log: the module's init returns to the fake address 9, EAC PEEKs the result (1)
    and PTRACE_DETACHes; the bootstrapper then polls `/tmp/eac_wine_pid_D111` (0xD111 = the game
    child 53521) 18080 times, ENOENT, and exits. The owner saw the game close with no message.
    The game child (eldenring.exe under wine, pid 53521, reparented to init) was still alive and
    never wrote a Wine log line. gdb: main thread in dl_iterate_phdr waiting for an rtld write lock,
    3 threads in rtld waiting for the read lock, 3 EAC module threads running module code; one
    stopped right after a `syscall` instruction with rax 22: a raw Linux syscall executed by the
    FreeBSD kernel. Cause: winesud keeps settings per thread (OSD) and copies them only on fork;
    child mode turned Linux syscall handling on for the loading thread only, so every thread the
    module starts runs its Linux syscalls natively and its workers never work.
    Fix (package _24), `files/eac-libc.c`: pthread_create@GLIBC_2.2.5 and @GLIBC_2.34 in child mode
    start the thread through a trampoline that turns winesud on for it (same allowed ranges) and
    then calls the module's routine (the shim's pthread_create does the rest); the allowed-range
    list is shared under a spinlock, a range one thread added is applied to others on their first
    trap. Test `tests/eac_child_mode.c` (c6-shim-env): a module thread's raw getpid/gettid return
    the Linux results: PASS. If the deadlock in rtld remains after this, the next suspect is the
    child-mode SIGSYS handler running inside an rtld-locked section.
60. **2026-12-22 22:34: ELDEN RING on _24: module threads now run; the game child segfaults (NULL) during EAC init -> 210 '(#2) (0)'.**
    With Linux syscall handling on module threads (PLAN 59) the init gets further than on _23:
    maps x5, Certificates/base.bin, eldenring.exe and now also `Game/DLC.bdt` are stat'ed, then
    `pid 64327 stopped by signal 11 at rip 0x267d0cd80 rax 0x270856130`, si_addr 0x0 trapno 12
    (page fault on NULL). EAC passed the signal on (`ptrace(PTRACE_CONT, sig 11)`), so the child
    died of a real crash -> 210 (#2). Which object holds rip is unknown (no maps in the log; a
    guess with the _23 layout put it in libc6-shim's expl, not credible).
    Next (package _25): eac-netfix logs, at every SIGSEGV/SIGBUS/SIGILL/SIGABRT stop of a traced
    child, the thread id, `rip = <file>+<offset>` from the child's KERN_PROC_VMMAP and up to 12
    code addresses found on its stack (file+offset), with rsp/rbp/rdi/rsi. Checked with a traced
    child that dereferences NULL: `rip 0x20187c = fault+0x87c` and its callers.
    Note for later: FreeBSD ptrace reports signals of every thread of the child to the tracer;
    Linux only for the traced thread (EAC does not use TRACECLONE). Here EAC re-injected the
    signal, so it did not matter, but other signals of module threads also stop the whole child.
61. **2026-12-22 23:48: ELDEN RING on _25: EAC passes again (301), no crash this run; the game process deadlocks in rtld.**
    anticheatlauncher.log 04:48:40 `301, 'Easy Anti-Cheat successfully loaded in-game'`. The _24
    NULL crash did not happen (intermittent). The game child 59886 hangs (and one from 23:47:36).
    procstat/gdb: EAC worker threads idle in shim pthread_cond_timedwait (PLAN 59 works), two
    threads in rtld lazy binding waiting for rtld_bind_lock (read), the main thread (Wine started:
    ntdll.so mapped) in dl_iterate_phdr waiting for a write lock, EAC module frames on its stack.
    procstat -v: rtld's code page 0x3951c817d000 and the stand-in's mmap page are private copies;
    diff against the files: rtld+0xb060 `r_debug_state` `55 48 89 e5 5d c3` -> `90 e9 9a 0f ff ff`
    (jmp into an anonymous memfd page just below rtld), stand-in `mmap@GLIBC_2.2.5` likewise: EAC
    hooks rtld's load notification (glibc: _dl_debug_state) and mmap.
    Cause: rtld.c dlopen_object takes rtld_bind_lock for writing and calls GDB_STATE ->
    r_debug_state (lines 3956, 4049) with it held; dl_iterate_phdr wlocks rtld_phdr_lock then
    rtld_bind_lock (line 4438-4439). FreeBSD's rtld locks are not recursive (glibc's dl_load_lock
    is), so EAC's hook -> dl_iterate_phdr waits for its own thread: Wine's first dlopen never
    returns, the game never writes /tmp/eac_wine_pid_<pid>, the bootstrapper exits.
    Fix (package _26), `files/eac-libc.c`: after the module loads (child mode) find the return
    addresses of every `call r_debug_state` in rtld's code (5 sites) and rtld's
    `_dl_iterate_phdr_locked@FBSDprivate_1.0`; the module's dl_iterate_phdr@GLIBC_2.2.5 and
    dladdr@GLIBC_2.2.5/2.34 use the locked iterator when such a return address is on the current
    thread's stack (the hook jumps, so rtld's return address stays there), otherwise FreeBSD's.
    The module is loaded RTLD_NOW (no lazy PLT lookups inside the hook) and its TLS block is
    allocated for the main thread at load (__tls_get_addr). Test `tests/eac_child_mode.c`: an
    EAC-style jmp hook on r_debug_state calling the stand-in's functions during dlopen: returns,
    35 objects, dladdr ok: PASS; the same hook with FreeBSD's dl_iterate_phdr hangs (alarm), which
    reproduces the game's deadlock.

62. **2026-12-23 01:30: ELDEN RING on _26, started from Hearth: EAC passes and the game reaches its main menu.**
    First time a native-FreeBSD Proton run gets an EAC game past the anti-cheat and into the game.
    Log: `eac-libc child: rtld r_debug_state 0x38a029a34060, 5 call sites, locked iterator found`
    (PLAN 61 fix active); the only three `eac-netfix: thread ... rip 0x9` lines are EAC's normal
    ptrace calls into the stand-in that return to fake address 9, not crashes. No deadlock and no
    crash. Not played yet: the PC was busy compiling, so FPS and in-game stability are still
    untested. Next: Helldivers 2 on _26 (same EAC path), then an ELDEN RING play test with
    `DXVK_HUD=fps` on an idle machine.

63. **2026-12-23 01:37: Helldivers 2 on _26: EAC passes (301), the game process dies 6 s later of SIGTRAP.**
    anticheatlauncher.log 06:37:40 `301, 'Easy Anti-Cheat successfully loaded in-game'`, then the
    bootstrapper polls `/tmp/eac_wine_pid_18096` (58669 times) and exits 0. /var/log/messages
    01:37:46 `pid 98454 (wine) ... exited on signal 5 (core dumped)`. Core
    /var/coredumps/wine.98454.core: si_code 2 (TRAP_TRACE), si_addr = rip = `__vdso_sigcode`
    (`call *(%rsp)`, a signal frame just built); r11 0x346 (TF set) and rcx 0x7000004be069: a raw
    syscall from EAC's mapped Windows code (anonymous r-x at 0x70000049d000), rax 0xfff (invalid
    number) with the trap flag set: an anti-debug probe. procstat -j on the core: the main thread
    has **every signal blocked**; procstat -i: SIGTRAP reset to default.
    Two FreeBSD differences:
    a. amd64_syscall() posts TRAP_TRACE after any syscall entered with PSL_T, after winesud's
       SIGSYS frame is built, so the trap lands at sigcode before the SIGSYS handler runs. Linux
       has no such trap (single step comes after sigreturn restores TF, which Wine's SIGSYS path
       already keeps).
    b. The game process starts with a full signal mask (inherited across EAC's fork/exec of the
       game). With a signal blocked, trapsignal() + kern.forcesigexit kill the process instead of
       delivering it. The _24 ELDEN RING NULL crash core (wine.64327.core) shows the same: main
       thread 126 signals blocked, so any SIGSEGV the game raises on purpose is fatal.
    Fix (package _27, ntdll signal_x86_64.c): trap_handler ignores a TRAP_TRACE whose rip is the
    sigcode trampoline (bytes ff 14 24, si_addr == rip); call_init_thunk (start of every Windows
    thread) sets an empty mask when anything beyond server_block_set is blocked, with a WARN
    `thread %04x started with %u extra signals blocked`. signal_x86_64.o builds. Where the full
    mask comes from (EAC's child, libthr fork or the shim) is still open; the WARN line shows it.

64. **2026-12-23 13:29 / 16:18: HELLDIVERS 2 and ELDEN RING on _27, both from Hearth "Through Hearth" (steam_mode direct).**
    HD2 13:29: EAC passes as in 63, game child 86608 detached (`ptrace(req=0x11, pid=86608)`), then
    /var/log/messages 13:29:41 `pid 86608 (wine) exited on signal 5 (no core dump - other error)`:
    the _27 trap_handler/sigmask fix did not cover it. No core because **/var/coredumps is full**
    (20G quota, 0B free). The game child's Wine trace is missing from this log (only eac-netfix
    lines), so the `started with N extra signals blocked` WARN cannot be checked. Hearth's env field
    had `PROTON_LOG=+seh,+process %command%`, so WINEDEBUG ended in `+process %command%` (Hearth
    parse_env now drops a trailing `%command%`).
    ER 16:18: EAC 301, game reaches the menu, but online says it cannot connect. Steam API side:
    `SteamAPI_Init(): Loaded ... steamclient64.dll OK`; Hearth's `steamclient-1245620.log` shows
    the game asked only for GetSteamID, BIsSubscribedApp, RequestCurrentStats and GetAchievement,
    **never for an auth session ticket or an encrypted app ticket**, so the failure is before any
    Steam login step. Either ER checks something Hearth's client does not answer (method not
    logged), or the in-game EAC client reports not-ready/violation to the game. Next: A/B the
    same build with "Through Steam" (Valve's client). Online works through Steam -> Hearth client gap;
    fails through Steam too -> EAC/proton side.

65. **2026-12-23 17:47: HELLDIVERS 2 on _27 ktraced: SIGTRAP is not reset by anyone; kern.forcesigexit does it.**
    A watcher (same user) attached `ktrace -t cnsi` to the game process 89807 and sampled
    `procstat -i`: TRAP `--C` from 17:47:38.38 (Wine's sigaction(SIGTRAP) at init), `---` at
    17:47:40.72, death 17:47:41 (signal 5, core wine.89807.core). No sigaction(SIGTRAP) after Wine's.
    The end of the trace: `CALL [603]` (raw NT syscall from EAC's Windows code, trap flag set),
    `PSIG SIGSYS caught handler=0x2645e8920` (winesud's frame, handler not run yet), then
    `PSIG SIGTRAP SIG_DFL code=TRAP_TRACE`. Earlier TRAP_TRACEs (after sigreturn restores TF) were
    caught normally. Every PSIG shows the same handler: libthr's wrapper, which installs all
    handlers with every signal masked. So after the SIGSYS frame SIGTRAP is masked, and
    amd64_syscall()'s `traced` trapsignal() (trap.c:1272) hits kern_sig.c:2171: forcesigexit sets
    SIG_DFL and the process dies. 63b ("full signal mask inherited") was this mask, not an inherited
    one; the _27 call_init_thunk unmask is harmless but not the fix.
    Fix (package _27 rebuild, ntdll signal_x86_64.c signal_init_process): on FreeBSD install the
    SIGSYS handler with `syscall(SYS_sigaction, ...)`, bypassing libthr, so the frame mask is
    server_block_set (no SIGTRAP). The trap is then delivered on top of the SIGSYS frame, and _27's
    trap_handler ignores it (rip at sigcode). signal_x86_64.o builds; package building.

66. **2026-12-23 20:22: HELLDIVERS 2 on rebuilt _27 (SIGSYS via SYS_sigaction, PLAN 65): past the SIGTRAP, game window opens; dies after ~3 min of SIGSEGV in NVIDIA's Reflex thread.**
    EAC 301; watcher: TRAP `--C` from 20:22:43 (never reset again: 65 fixed). Window shown (black,
    PC loaded). /var/log/messages 20:25:45 `pid 22943 (wine) exited on signal 11` (no core: disk).
    ktrace end: thread `vkLowLatencySleepTiming` (a thread of libnvidia-glcore.so, started for
    VK_NV_low_latency2 / Reflex; game log `nvLowLatency2 : 1`) loops `poll(fd,1,0)`, then
    `PSIG SIGSEGV caught code=SEGV_MAPERR`, one sigprocmask, and 25 us later `PSIG SIGSEGV SIG_DFL`:
    the fault is inside the NVIDIA driver; Wine's segv_handler then faults again on this non-Wine
    thread (SIGSEGV masked by libthr's frame -> forcesigexit). Next: A/B with
    `VKD3D_DISABLE_EXTENSIONS=VK_NV_low_latency2` (Reflex off). If that runs, the driver/low-latency
    path is the bug (roadmap: NVAPI/Reflex); also look at why segv_handler faults on a foreign thread.

67. **2026-12-25: ELDEN RING (20:54) + NIGHTREIGN (21:28) from Hearth: EAC passes, the game refuses online mode.**
    Both anticheatlauncher.log: `301, 'Easy Anti-Cheat successfully loaded in-game'`. Hearth
    steamclient-<appid>.log: `Valve confirmed <appid> live`, `Session … online=1`, but the game asks only
    for GetSteamID, BIsSubscribedApp, stats and achievements: **no BLoggedOn, no auth/web-API/encrypted
    ticket**. Socket watch (20:24): only the EAC CDN and `api.epicgames.dev` (~50 s), nothing to
    FromSoftware. The `EasyAntiCheat` case symlinks (Hearth fix_eac_case, 20:46) were in place for the
    21:28 NIGHTREIGN run and it still failed, and ELDEN RING has the right case, so case is not the
    whole cause. The game process's EAC module and EOS SDK work through libc6-shim / winsock, which the
    Wine log cannot show (ER log: no Linux syscalls and no netfix lines in game pid 01b0).
    Next: (a) the Through-Hearth vs Through-Steam A/B (hearth-launcher reference/online-checks.md);
    (b) `online-trace.sh nightreign.exe` (new; ktrace -i on the game tree as the same user, no sudo,
    plus a socket watch), then `online-summary.sh` for failed opens and connect targets.
    **21:38 NIGHTREIGN traced** (/tmp/online-trace.1225-2138, 1.5 GB ktr; bootstrapper pid 19928, game
    19929): (1) not Hearth, not network: TLS sockets to api.epicgames.dev (104.18.124/125.108:443,
    Cloudflare) and the EAC CDN; Wine crypt32 misses `/etc/ssl/certs/ca-certificates.crt` but then
    loads the `/etc/ssl/certs/*.0` hash dir (roots fine). Nothing to FromSoftware. (2) The game opens
    `EasyAntiCheat/Certificates/base.bin` + `base.cer` fine (case links work). (3) **The bootstrapper
    polls `/tmp/eac_wine_pid_4DD9` (= game pid 19929) 205444 times, ENOENT, then exits**, as in every
    run since PLAN 59/63. The name is only in start_protected_game.exe (`/tmp/eac_wine_pid_%X`), not
    in Wine, the EOS DLL or the game exe: the writer is the (encrypted) EAC module inside the game once
    the game's EOS anti-cheat client reaches it. So the game-side EAC never comes up, the EOS
    AntiCheatClient is not ready, and the game refuses online. This is the Proton/child-mode side.
    (4) Bootstrapper also misses `<x86_64-unix dir>/EasyAntiCheat\Certificates\runtime.conf` (module
    derives its base dir from the stand-in's location; it still reached 301). (5) The Game dir's
    `eossdk-win64-shipping.so` is an **aarch64** ELF (ARM depot file), unused on amd64.
    Wine cannot trace native x64 DLL calls (+snoop is i386-only), and the game's EOS log callback
    output goes nowhere we capture. Next: an EOS log tap (ntdll: when eossdk-win64-shipping.dll
    loads, wrap EOS_Logging_SetCallback/SetLogLevel and print `[AntiCheatClient]`/Connect lines to
    the Wine log), to see which EOS anti-cheat step fails in the game.

68. **2026-12-25 22:01: root cause of "cannot connect": Wine re-execs the game and drops EAC's injected module.**
    Same trace (/tmp/online-trace.1225-2138) plus the ER 20:54 log. Game pid 19929: `execve` at 3.376 s
    (EAC's child starting Wine for nightreign.exe, via netfix: log `eac-netfix: re-exec of our own
    binary`), EAC injects its module at the entry point (`eac-libc child: dlopen(/proc/self/fd/3)`,
    module reads Certificates/base.bin at 3.42 s), then **a second `execve` at 4.29 s**: Wine's
    `__wine_main -> check_command_line -> reexec_loader` (argv[0] is the game name, not "wine";
    FreeBSD's `pre_exec()` always returns 1 to apply RLIMIT_DATA) tries `i386-unix/wine` (ENOENT) and
    re-execs `x86_64-unix/wine`. The new image has no module: in the game there is no `eac-libc:
    handed N module code ranges to ntdll` and no `Linux code range` (the fresh LD_PRELOAD stand-in has
    no module), nothing writes `/tmp/eac_wine_pid_<pid>` (bootstrapper polls it 205444 times), EOS has
    no anti-cheat client and the game refuses online. Wine skips that exec only with
    `WINELOADERNOEXEC=1`, which its own loader exec sets; on Linux EAC copies the start-time
    environment (still holding it), on FreeBSD netfix passed the live `environ` (Wine unsetenv()ed it).
    Fix (package _28), `files/eac-netfix.c`: the re-exec of our own binary adds `WINELOADERNOEXEC=1`
    and applies Wine's FreeBSD pre_exec limit (RLIMIT_DATA 32 MB) in the forked child before exec.
    Test `tests/eac_netfix_exec.c` (c6-shim-env): child sees WINELOADERNOEXEC=1 and the 32 MB limit,
    other execs unchanged: PASS. Expect on the next run: one execve in the game, `eac-libc: handed …
    module code ranges to ntdll`, `/tmp/eac_wine_pid_<pid>` created, online mode. If module threads
    then misbehave under ntdll's SIGSYS handler (they are not Wine threads), that is the next gap.
    Hearth: no client gap found (session online, no failing Steam call); the "Through Steam" A/B was
    not possible (Valve's client crash-loops since 21:30).

69. **2026-12-25 22:45 / 22:50: NIGHTREIGN on _28: no second exec, but the game process dies of SIGSEGV after EAC detaches.**
    The _28 fix works (`eac-netfix: re-exec of our own binary: ... WINELOADERNOEXEC=1`, one exec). Cores
    wine.87625/wine.88543 (room made by deleting old UnrealEditor cores, owner OK): crashing thread is an
    EAC module thread, rip inside the module's memfd code (posixshm r-x 0x26694f000-0x266da0000; not in
    the core), siginfo SEGV_MAPERR **si_addr 0** (NULL read); main thread still in Wine startup
    (`__wine_main -> init_startup_info -> ... NtClose`). That thread's last calls (child-mode log): stat/
    open `/proc/modules` (linprocfs: empty), readlink `/proc/self/exe` x2 (57 bytes), clock_gettime, crash.
    Before _28 this code never ran with Wine up (the re-exec dropped the module), so this is new ground.
    Two glibc/FreeBSD dl differences found in the stand-in (probe + tests): (a) the memfd module
    (fdlopen) has **NULL** names on FreeBSD: link_map l_name, dl_iterate_phdr dlpi_name, dladdr dli_fname;
    glibc gives the dlopen path ("/proc/self/fd/N"), never NULL; (b) glibc's dlopen handle is the
    object's struct link_map (Linux code reads ->l_name/->l_addr/->l_next and passes link_maps to dlsym);
    FreeBSD's is rtld's Obj_Entry (read as a link_map: garbage; the old stand-in's handle segfaults the
    updated child-mode test exactly there). Either can give a NULL read after the exe-path readlink.
    Fix (package _29), `files/eac-libc.c`: dlopen returns the link_map and remembers link_map->handle;
    dlsym/dlclose map link_maps back (also any r_map entry, by name); memfd objects get l_name = the
    dlopen path, and dl_iterate_phdr/dladdr fill NULL names from it; every dlsym in child mode and every
    failed dlsym is logged (`eac-libc child: dlsym(...)`). Tests (c6-shim-env): new
    `tests/eac_libc_linkmap.c` PASS; `tests/eac_child_mode.c` (now uses the stand-in's dlsym and checks
    the handle's l_name) PASS; `tests/eac_netfix_exec.c` PASS. If the crash stays, the dlsym log names the
    lookup; the next suspect is the empty linprocfs `/proc/modules`.

70. **2026-12-25 23:20: NIGHTREIGN on _29: Wine now starts in the game with EAC's module; then a module thread's SIGSYS crashes in ntdll.**
    New in the log: `eac-libc child: dlopen(...) handle ... -> link_map ...`, `dlsym(..., x) = 0x26713ab66`
    (link_map handles work) and, first time ever, `eac-libc: handed 2 module code ranges to ntdll` (Wine's
    ntdll came up in the game with the module present). Core wine.47648: thread 1 = an EAC module
    pthread; `<signal handler> -> sigsys_handler -> <signal handler> -> segv_handler`, siginfo si_addr
    0x340. The module thread (not created by Wine, GSBASE 0, no TEB) made a raw syscall -> winesud
    SIGSYS -> Wine's sigsys_handler, which now owns SIGSYS process-wide; it calls init_handler()/
    get_syscall_frame() first, reading the TEB through GSBASE 0 -> fault at 0x340 -> segv_handler faults
    the same way (as in PLAN 66 for NVIDIA's thread).
    Fix (package _30): ntdll sigsys_handler (FreeBSD) first checks amd64_get_gsbase(); with no TEB it
    passes the signal to the stand-in's new export `eac_child_sigsys` (= its child-mode handler: Linux
    syscalls from module code emulated, FreeBSD library syscalls allowed + retried), looked up in
    eac_libc_load; without the stand-in it turns winesud off for that thread and retries. Files:
    work-tree signal_x86_64.c -> files/patch-dlls_ntdll_unix_signal__x86__64.c (makepatch),
    files/eac-libc.c + eac-libc.map. signal_x86_64.o builds; stand-in tests PASS. Next if it still
    fails: segv_handler on foreign threads (also PLAN 66), and the child-mode emulator's coverage for
    module threads that keep running under Wine (watch `(not emulated)` lines).

71. **2026-12-25: package _31: Wine signal handlers on threads Wine did not create; Linux file audit for EAC.**
    (a) Crash handler: segv_handler (SIGSEGV/SIGBUS/SIGILL), trap_handler and fpe_handler start with
    `foreign_thread_signal()` (FreeBSD): GSBASE 0 = no TEB (EAC module pthreads, NVIDIA's
    vkLowLatencySleepTiming of PLAN 66). It writes `wine: signal N (code C) on thread T that Wine did not
    create: rip R, address A ...`, sets the kernel's SIG_DFL (raw SYS_sigaction) and returns, so the
    instruction faults again and the core is at the real fault, not inside segv_handler; SIGTRAP is only
    logged. (No Windows exception is possible without a TEB.)
    (b) Audit of every Linux path EAC opened in today's NIGHTREIGN/ELDEN RING logs (bootstrapper via ntdll,
    game via the stand-in). Differences from a Linux host, fixed in both ntdll linux_virtual_file and the
    stand-in proc_fake_text: `/proc/modules` empty in linprocfs -> real kld list in Linux format
    (`name size refs - Live 0x0000000000000000`, kernel left out); `/etc/mtab` ENOENT -> same text as
    /proc/mounts; `/etc/hostname` ENOENT -> gethostname(); `/run/host/*`, `/run/.containerenv` EACCES
    (this /run is unreadable) -> ENOENT as on a Linux host outside a container. Fine as they are:
    os-release (FreeBSD), machine-id, DMI, cpuinfo, net/route, mounts, maps, status/comm/cmdline, exe;
    /lost+found ENOENT (normal on many Linux filesystems).
    (c) Stand-in gaps found by the new tests: its glibc `open()` sent plain-flag opens to libc6-shim
    before checking the faked files (only raw syscalls saw them) -> faked files first; the module also
    imports `fopen`/`fopen64` (shim: FreeBSD fopen, no /proc) -> new wrappers serving faked files.
    Tests: eac_child_mode.c (adds /proc/modules via open and fopen) PASS, eac_libc_linkmap.c PASS,
    eac_netfix_exec.c PASS; probe: /etc/hostname, /etc/mtab served, /run/host ENOENT. ntdll
    signal_x86_64.o builds. Next (owner order): ptrace differences, then the libc6-shim import re-check.

72. **2026-12-25: package _32: ptrace per-thread semantics; automated libc6-shim import check; FromSoftware server check.**
    (a) ptrace: SIGKILL on a stopped tracee was already Linux-like (eac_kill / raw kill use PT_KILL).
    The other difference: Linux traces one thread; threads started later are untraced unless
    PTRACE_O_TRACECLONE (8), so their signals reach their handlers with no stop. FreeBSD stops the whole
    process for any thread's signal. netfix now records the traced thread at the tracee's first stop
    (and at its exec event) and, without TRACECLONE, delivers signal stops of other threads at once,
    hidden from the tracer (`eac-netfix: pid P: signal S of untraced thread T delivered (stop hidden)`);
    syscall/exec/SIGTRAP/SIGSTOP stops untouched. New test `tests/eac_netfix_threads.c`: PASS (old
    netfix: FAIL, the thread's SIGUSR1 reached the tracer); traceme, linuxchild, exec tests PASS.
    (b) `scripts/eac-imports-check.sh` (proton-freebsd-debug): reads the stand-in's `module imports:`
    lines from the Proton logs and classifies each import: stand-in / real shim / shim STUB (calls
    backtrace before any branch = "is not implemented" + abort) / FreeBSD libgcc_s, libthr, libm,
    libcxxrt / weak / MISSING. Current module (220 imports): 0 STUB, 0 MISSING; to watch: __newlocale
    and glob (real shim code that asserts on some Linux arguments). Exit 1 on any STUB/MISSING. Run it
    after each EAC module update (anticheatlauncher.log shows "Response Code: 200" = new module).
    (c) FromSoftware: cl-steam.fromsoftware-game.net resolves and TLS 1.3 verifies from FreeBSD. No run has
    reached FromSoftware's login yet (the game stopped at EAC/EOS); its login is a Steam auth session
    ticket, the same path DARK SOULS II uses online through Hearth. Next: an online-trace.sh run on _32.

73. **2026-12-25 23:58: NIGHTREIGN on _32 (online-trace.1225-2357): the game opens with EAC's module inside, no crash; still offline.**
    Log: one exec (`WINELOADERNOEXEC=1`), `eac-libc: handed 2 module code ranges to ntdll`, module threads'
    SIGSYS during the trace window delivered (`signal 12 of untraced thread ... delivered`, PLAN 72), no
    signal-11 deaths after 23:24. After Wine is up the module works in the game: reads
    /proc/<pid>/status (TracerPid) repeatedly, stats data0-3.bdt, eossdk, steam_api, clock_gettime loops.
    Still: `/tmp/eac_wine_pid_<pid>` never appears (34006 polls), so the in-game EAC never reports ready.
    Network: TLS to api.epicgames.dev (104.18.124.108:443) held ~50 s, EAC CDN (CloudFront), hearth-link
    up; nothing to FromSoftware; no failed connect. The decision is inside EOS / its anti-cheat client.
    gdb on the game is out (EAC checks TracerPid). Next tool (package _33): **EOS log tap** in
    dlls/ntdll/loader.c (PE side; WINEDEBUG=+eos only): when the native eossdk-win64-shipping.dll loads,
    its EOS_Logging_SetCallback/SetLogLevel exports are pointed at wrappers that copy every EOS log line
    to the Wine log (`trace:eos:eos_tap_callback EOS <level> [<category>] <message>`) at VeryVerbose and
    still call the game's callback. loader.o builds. Run with Hearth env `PROTON_LOG=+seh,+process,+eos`.

74. **2026-12-26 00:21: NIGHTREIGN on _33 with +eos: EOS says "Anti-cheat client not available"; cause = EAC's mmap hook never sees Wine's DLL mappings.**
    The tap works: `tapped EOS_Logging_SetCallback`, `game set its EOS log callback`, then EOS 1.19.0.7
    (OS=Wine/11.0): `[LogEOSAntiCheat] [AntiCheatClient] Anti-cheat client not available. Verify that the
    game was started using the anti-cheat bootstrapper` at 28700.401, right after EOS reads
    EOS_USE_ANTICHEATCLIENTNULL. Everything else in EOS succeeds (SDKConfig, `ConnectClientAuthTask
    Success` = Epic Connect login OK, product config, metrics). So the game is offline only because EOS
    finds no EAC client in the game.
    How EAC connects: in the game the module looks up nothing from Wine (only its own entry `x`), imports
    no setenv; EOS's DLL only checks wine_get_version; Wine has no EOS-EAC code (only the legacy
    easyanticheat_x64 bridge in loadorder.c). EAC hooks glibc's mmap (PLAN 61: jmp patched into the
    stand-in's mmap@GLIBC_2.2.5). On Linux that is the mmap Wine's ntdll uses to map every PE DLL, so EAC
    sees eossdk-win64-shipping.dll being mapped and installs its client; on FreeBSD ntdll calls libc.so.7's
    mmap and the hook never fires.
    Fix (package _34): ntdll virtual.c `pe_file_mmap()` for the two PE file mappings (map_pe_header,
    map_file_into_view) calls the stand-in's mmap@GLIBC_2.2.5 when it is loaded (set from eac_libc_load
    via `virtual_set_eac_mmap`, log line `PE file mappings via the stand-in's mmap@GLIBC_2.2.5`); flags used
    there are equal on both systems; SIGSYS is not in server_block_set, so EAC's hook can make its
    emulated syscalls under virtual_mutex. Objects build. Expect: no "client not available", EOS
    AntiCheatClient messages about a session, `/tmp/eac_wine_pid_<pid>` appearing, online mode.
    Also: `make makepatch` skipped dlls/ntdll/loader.c (no .orig); patch-dlls_ntdll_loader.c written by
    hand (dry-run OK); .orig copies now made before first edits (unix_private.h).

75. **2026-12-26 00:40: NIGHTREIGN on _34: PE mappings go through the stand-in's mmap (`023c: PE file mappings via the stand-in's mmap@GLIBC_2.2.5`), EOS still "Anti-cheat client not available".**
    No ntdll-emulated Linux syscall from any Wine thread of the game (only the 2 `Linux code range` lines):
    EAC's code never ran on a Wine thread, so either the mmap hook is not on the function we route to, or
    it records silently and EOS finds the client some other way. Diagnostic build _35: `eac hooks:` lines
    (+seh) dump the first 8 bytes of stand-in mmap/mmap64/dlopen/dlsym/dl_iterate_phdr/dladdr/open/fopen/
    pthread_create, FreeBSD mmap/mprotect/munmap/dlopen/dlsym/pread and rtld r_debug_state, marked
    "patched (jmp)", once at Wine start in the game and again when eossdk-win64-shipping.dll is mapped
    (that mapping is logged too). Tells which functions EAC hooks and whether the hook is live then.

76. **2026-12-26 00:58: NIGHTREIGN on _35 (hook dump): EAC patches only the stand-in's mmap and rtld's r_debug_state; EOS still finds no client.**
    `eac hooks:` in the game (023c) at Wine start and when eossdk is mapped: stand-in mmap@GLIBC_2.2.5
    `90 e9 2a 08 ff ff` (patched), rtld r_debug_state `90 e9 9a 0f ff ff` (patched); stand-in mmap64,
    dlopen, dlsym, dl_iterate_phdr, dladdr, open, fopen, pthread_create and FreeBSD mmap/mprotect/munmap/
    pread untouched. All eossdk-win64-shipping.dll mappings now go through the patched mmap (header at +0,
    sections at unaligned offsets +0x400.. that fall back to read(), as on Linux), yet no module syscall
    happens between the mapping (30610.574) and EOS's verdict (30610.748); the module's /proc/self/maps
    reads are before Wine starts and periodic afterwards. (Also: in the game, `dlsym(RTLD_DEFAULT,
    "dlopen")` finds the stand-in's dlopen first: it is LD_PRELOADed.)  The client hand-off is therefore
    not (only) the mmap hook. Diagnostic _36: `eac patch:` lines list every byte range that differs
    between memory and file in the executable segments of every loaded file (ntdll.so, libc, libthr,
    rtld, stand-in, ...), with the nearest symbol, at Wine start and when eossdk is mapped: shows any
    patch EAC makes inside Wine itself.

77. **2026-12-26 01:17: NIGHTREIGN on _36 (full code scan): EAC patches nothing in Wine; Wine's unix libraries lack what a Linux ELF symbol lookup needs.**
    `eac patch:` scan of every loaded file at Wine start and when eossdk maps: only the stand-in's mmap
    (+0x77d0) and ld-elf.so.1+0xb060 (r_debug_state) differ (libGLX_nvidia / libnvidia-glcore show 14k /
    102k "differences" = relocations NVIDIA keeps in executable segments, not EAC). EOS still: "Anti-cheat
    client not available". The eossdk-win64-shipping.so next to the DLL is aarch64 in both games: it comes
    from the shared second depot (1245624 / 2622383, no osarch) that Valve's client installs too; it is
    for ARM Proton, not used on x86 (Hearth's depot filter is right).
    So EAC's in-game hand-off goes through its r_debug_state hook (libraries Wine dlopens) and its own
    reading of those libraries. Found: Wine's binaries built by the port have **only DT_HASH, no
    DT_GNU_HASH** (ntdll.so, win32u.so, the loader); FreeBSD's base libs and our stand-in have both. And,
    as in PLAN 12-13, FreeBSD rtld leaves .dynamic d_ptr entries as offsets where glibc makes them
    absolute; EAC's own lookups use them as pointers (that crashed EAC on the stand-in back then).
    Fix (package _37): port Makefile `LDFLAGS+= -Wl,--hash-style=both` (all of Wine's unix libraries and
    the loader get GNU hash, as on Linux); the stand-in's .dynamic rewrite generalized
    (`eac_fix_dynamic_all`, only Wine's own objects: /lib/wine/ and the loader, NVIDIA etc. untouched),
    called by ntdll at Wine start (`glibc-style .dynamic set for Wine's objects`) and after each unix
    library dlopen (dlopen_dll, unix lib loader). Stand-in tests PASS; 34 unix libs relinked.
    Open: if EAC parses ntdll.so inside its r_debug hook at load time (before ntdll runs), the .dynamic
    rewrite comes too late; then it has to happen in rtld itself (custom ld-elf.so.1 patch) or in the
    stand-in at that hook.

78. **2026-12-26: the "too late" risk of 77 confirmed and fixed with a private rtld for the wine loader (package _38).**
    FreeBSD rtld's dlopen_object(): GDB_STATE(RT_CONSISTENT) (r_debug_state, where EAC hooks) comes
    before initlist_objects_ifunc() and the constructors, so no code in ntdll.so can fix its .dynamic in
    time; ntdll's own rewrite (_37) happens after EAC's hook already looked. Scratch test (EAC-style jmp
    hook on r_debug_state, r_debug found through the main program's DT_DEBUG because FreeBSD calls
    r_debug_state(NULL, lm)): system rtld -> `offset (FreeBSD style)` at RT_CONSISTENT.
    Fix: `rtld/` (new, like kmod/): patch-rtld.c adds glibc_dynamic_compat() to relocate_object()
    (after relocation, before RELRO and RT_CONSISTENT; only objects with /lib/wine/ in the path and the
    wine loader); build.sh builds ld-elf.so.1 from FREEBSD_SRC via git archive (checkout untouched; the
    six libc_nossp_pic objects built locally, /usr/lib/libsys_pic.a). Test with it: lib/wine library
    `absolute (glibc style)` at RT_CONSISTENT, other library still `offset`; a patchelf'd wine loader
    using it creates a prefix and runs `cmd /c echo hello-from-wine`. Port: BUILD_DEPENDS patchelf;
    post-build runs rtld/build.sh (skipped with a message without FREEBSD_SRC); post-install installs
    files/libexec/ld-elf.so.1 and sets it as interpreter of files/bin/wine and
    files/lib/wine/x86_64-unix/wine (patchelf adds one page at 0x23ffff000, below the loader).
    Risk: the private rtld must match the system libc; rebuild the port after base updates.

79. **2026-12-26 01:56: NIGHTREIGN on _38 (private rtld active): still "Anti-cheat client not available". Cause found by search: Wine must write /tmp/eac_wine_pid_<pid>.**
    _38 is really used (loader interpreter = files/libexec/ld-elf.so.1, `glibc-style .dynamic set` in the
    log); EOS unchanged; no anti-cheat DLL load attempted; the launcher still polls
    `/tmp/eac_wine_pid_51AF` 42329 times. Web search for that name: starcitizen-lug/patches
    `wine/eac_60101_timeout.patch` ("Avoids EAC error 60101 due to a timeout waiting for the eac_wine_pid
    file"): **Wine itself** writes `/tmp/eac_wine_pid_<getpid() in hex>` with the process's Wine pid as a
    raw DWORD, in server_init_process() right after set_thread_id(), when EAC_LAUNCHERDIR is set, and
    unlinks it at exit (atexit + abort_process). wine-cachyos has no such code (grep: none), so the
    launcher never learns the game's Wine pid and never finishes the client hand-off; that is why
    `/tmp/eac_wine_pid_*` never appeared in any run since PLAN 59 (not EAC's module, not FreeBSD).
    Fix (package _39): dlls/ntdll/unix/server.c create_eac_wine_pid()/delete_eac_wine_pid() (same
    behaviour; written when EAC_LAUNCHERDIR is set or the EAC stand-in is in LD_PRELOAD, i.e. EAC's
    re-exec'd game; trace:server `wrote /tmp/eac_wine_pid_<X> (wine pid <id>)`), thread.c abort_process
    unlinks it. server.o/thread.o build. The _34-_38 changes (mmap routing, GNU hash, .dynamic, private
    rtld) are real Linux-compat fixes but were not this hand-off.

80. **2026-12-26 02:06: NIGHTREIGN on _39: /tmp/eac_wine_pid_12C38 appears (content 0x23c = the game's Wine pid), the launcher reads it after 284 polls; EOS still "client not available".**
    First run where the launcher's wait ends normally (it used to poll ~40000 times and give up).
    Launcher after reading it: `unimplemented Linux syscall 87` (unlink of the pid file), DMI/container
    probes, fcntl O_NONBLOCK on fd 0x33, TLS, `Terminating with: 0`. EOS's verdict comes 1 s later
    (35016.665) with no visible syscall: so the pid file was a real missing piece (Wine's job) but not the
    EOS hand-off itself.
    Fix (package _40): Linux syscalls 82 rename, 83 mkdir, 84 rmdir, 87 unlink, 263 unlinkat (AT_REMOVEDIR
    0x200 -> 0x800) in ntdll's emulator and the stand-in's child-mode emulator.
    Next: one run with `PROTON_LOG=+seh,+process,+eos,+module` to see which module/export/named lookups
    EOS makes right before its verdict (LdrGetDllHandle/LdrGetProcedureAddress traces).

81. **2026-12-26: package _41 part 1+4: every Wine start lost 30 s to driver timeouts; wrong available memory.**
    (1) NIGHTREIGN log: `err:service:process_send_command receiving command result timed out` for
    winebus, wineusb and winebth, 10 s each (34973.8 -> 35003.8), before the game even starts.
    Reproduced without a game: `wine cmd /c echo` in a fresh prefix took 32-35 s. gdb on the stuck
    winedevice.exe: winebus.so sdl_bus_init -> SDL2 HIDAPI -> libusb_get_string_descriptor ->
    libusb_control_transfer blocked (wchan WCTRL). libusb probe: libusb_open() of the Corsair SCIMITAR
    PRO RGB mouse (1b1c:1b3e) takes 9.9 s on FreeBSD, every other device 0 s; config descriptors read in
    0 s without opening. (The ntoskrnl "access violation" at FFFFEFFFFEB8C155 before it is Proton's
    deliberate kernel-mode return address in call_driver_init, repaired by its vectored handler.)
    Fix: winebus bus_sdl.c (FreeBSD) lists USB devices whose interfaces are all HID with a boot
    keyboard/mouse interface (3/1/1, 3/1/2) in SDL_HIDAPI_IGNORE_DEVICES before SDL starts (libusb
    dlopen'ed, descriptors only); wineusb unixlib.c skips the same devices before libusb_open. Scratch
    test: `wine cmd /c echo` 35 s -> 5 s; trace `SDL_HIDAPI_IGNORE_DEVICES=0x03f0/0x034a,0x1b1c/0x1b3e`
    (keyboard, mouse) and the Xbox One controller still found (`Xbox One S Controller`, XInput).
    (4) SystemPerformanceInformation on FreeBSD: available memory came from hw.usermem (physical minus
    wired: counts the page cache as free) -> free + inactive pages; swap from vm.swap_total +
    vm.swap_info (was the macOS-only VM_SWAPUSAGE); SystemProcessorIdleCycleTimeInformation (was a stub)
    from kern.cp_times idle ticks x machdep.tsc_freq / stathz. Scratch test, systeminfo "Available
    Physical Memory": 20887 MB -> 8053 MB (real free+inactive).

82. **2026-12-26: package _41 part 7 + kmod/procvm: process_vm_readv/writev for FreeBSD.**
    New kmod/procvm (every line commented): procvm.ko registers procvm_readv/procvm_writev (dynamic
    syscall numbers via SYSCALL_MODULE, Linux's arguments) built on proc_rwmem() with
    PRVM_CHECK_DEBUG|PRVM_BLOCK_EXEC on a pget(PGET_HOLD|PGET_NOTWEXIT) process, the same checks as
    /proc/<pid>/mem; Linux semantics (in-order scatter/gather, partial count, EFAULT, flags 0, 1024
    iovecs). procvm_linux.ko (depends on linux64, procvm) points linux_sysent[310/311] (Linuxulator
    DUMMY stubs) at it and restores them on unload. wineserver server/ptrace.c: procvm first (found by
    modfind("sys/procvm_readv")+modstat; SIGSYS ignored once used so an unloaded module only means
    ENOSYS -> fallback), else /proc/<pid>/mem as before. Both .ko build (-Werror);
    tests/procvm_test.c builds (needs the module loaded: owner to run `sudo kldload procvm`).
    Owner loaded both (syscalls 211/210). First run: every call EINVAL: the test passed counts/flags to
    variadic syscall() as int literals, so the upper 32 bits of the registers were garbage and the
    kernel (u_long, as Linux) saw huge counts; the wineserver call had the same bug. Fixed in both
    (unsigned long casts; test macro PV()). Then tests/procvm_test: PASS (running child read 64 bytes
    while its counter grew 1187823 -> 5675865; write seen; gather "writ" "te" "n by"; partial 16;
    EFAULT/EINVAL/ESRCH). Linuxulator: tests/linux_procvm_readv.c (static Linux binary, raw syscalls,
    brandelf Linux) gets the right count and data from syscall 310: PASS (was ENOSYS).
    End to end (_41 staged, procvm loaded): new test emulators/proton-cachyos/tests/read_process_memory.c
    (ReadProcessMemory of another Wine process 2000 x 4 KiB, write + read back, unmapped read fails):
    PASS with both wineservers; 20.7 us/read with procvm vs 25.4 us with /proc/<pid>/mem; ktrace of
    wineserver: modfind, then 2003 dynamic syscalls (kdump shows them as `lkmnosys`) = the reads.

83. **2026-12-26: package _42: Wine's free-area search gave up on every busy slot (FreeBSD 15 mmap errno).**
    NIGHTREIGN on _39-_41 logs `err:virtual:try_map_free_area mmap() error Cannot allocate memory,
    range 0x7ffffff20000-0x7ffffffe3000` (5x at start). Cause: anon_mmap_tryfixed() on FreeBSD uses
    MAP_FIXED|MAP_EXCL and turned only EINVAL into EEXIST; FreeBSD 15 returns ENOMEM for a busy range
    (sys/vm/vm_mmap.c vm_mmap_to_errno: KERN_NO_SPACE -> ENOMEM). try_map_free_area() steps to the next
    slot only on EEXIST, so each busy slot ended the search and Wine fell back to a slower path.
    Fix (virtual.c): ENOMEM for a range inside user space (end <= 0x7ffffffff000) is EEXIST too.
    Test tests/topdown_alloc.c (256 x 1 MiB MEM_TOP_DOWN): _41 PASS with 273 such errors; _42 PASS,
    0 errors (old and fresh prefix). The winebth ZwLoadDriver c00000e5 in both is old (no Bluetooth).
    Also: roadmap item 6 (thread priorities) was marked "not written" but is in the package since
    PLAN 58; corrected.
    EAC note from the _39 log: EOS reads EOS_USE_ANTICHEATCLIENTNULL and logs "Anti-cheat client not
    available" in the same millisecond with no Wine call between (only +process/+loaddll were on, and
    no easyanticheat*.dll load). Still needs the +module run to see in-process lookups.

84. **2026-12-26: package _43: EAC's module could not name any fd; glibc syscall() aborted on unknown numbers; winebth failed at every Wine start.**
    (EAC) EAC's in-game module hooks the stand-in's mmap (PLAN 77) and imports readlink, realpath and
    syscall (union of `module imports:` over all logs, 220 names). readlink("/proc/self/fd/N") failed
    every way: libc6-shim's readlink -> EACCES; raw Linux 89/267 via lnx_path ->
    /compat/linux/proc/<pid>/fd/N -> linprocfs links fd to "/dev/fd", which a native process resolves to
    the native fdescfs (no linrdlnk) -> EINVAL (only /compat/linux/dev/fd/N resolves). So the module could
    never tell which file an fd (e.g. the one its mmap hook sees when Wine maps eossdk) belongs to.
    Fix (stand-in): proc_fd_link() via fcntl(F_KINFO): files by path, memfds "/memfd:<name> (deleted)"
    (FreeBSD memfds are SHM_ANON without a path: the stand-in's memfd_create and syscall 319 note
    fd->name, checked by inode), sockets/pipes "socket:[n]"/"pipe:[ino]" (F_KINFO's path is "internet"),
    closed fd ENOENT; used by raw 89/267, new readlink@GLIBC_2.2.5, readlinkat@GLIBC_2.4,
    realpath@GLIBC_2.3/2.2.5 (hidden versions) and exported as eac_fd_link for ntdll's emulator
    (linux_readlink_proc). First 64 lookups logged: `eac-libc: readlink <path> -> <target>`.
    glibc syscall(): libc6-shim knows 14 numbers (src/libc/sys/syscall.c: 1 2 9 39 57 125 186 202 228 234
    274 293 318 319) and aborts on any other. New syscall@GLIBC_2.2.5: child_linux_syscall first; shim
    only for 57/125/234/274/293; anything else -1 ENOSYS (Linux). Each number logged once:
    `eac-libc: glibc syscall(N, ...) = r (first use)`.
    Found on the way: the stand-in's syscall 319 called memfd_create() through the PLT, which bound to
    libc6-shim's aborting stub ("shim_memfd_create is not implemented"); now a static memfd_create_impl.
    Test tests/eac_proc_fd.c: PASS (13 checks); eac_child_mode (plain and c6-shim-env) and
    eac_libc_linkmap still PASS.
    (winebth) This Wine has no libdbus (SONAME_LIBDBUS_1 undefined) and FreeBSD has no BlueZ, so
    bluetooth_init returned STATUS_INTERNAL_ERROR: `ZwLoadDriver failed to create driver winebth:
    c00000e5` + `Auto-start service winebth failed to start: 1359` at every Wine start. Fix
    (winebth.sys/unixlib.c, FreeBSD): no connection = a bus with no radios (STATUS_SUCCESS); every
    other unix call already returns NOT_SUPPORTED without a connection and the event loop ends at once.
    Test tests/bluetooth_no_radio.c: _42 FAIL (service STOPPED); _43 PASS (RUNNING, no radio,
    ERROR_NO_MORE_ITEMS) in an old and a fresh prefix.
    Note: static look at eossdk-win64-shipping.dll: the anti-cheat client strings ("client not
    available") are not stored in clear text; not taken further (protected code). Next: NIGHTREIGN on
    _43 with PROTON_LOG=+seh,+process,+eos,+module; read the new readlink / syscall lines.

85. **2026-12-26 16:24: NIGHTREIGN on _43: EAC's module now names the files Wine maps; still "client not available". In the game it reads /proc/self/maps through the stand-in, which handed it linprocfs' FreeBSD-flavoured text (package _44).**
    Kernel side needs no reboot: ntsync, winesud, procvm, procvm_linux loaded; loader.conf has procvm.
    _43 log: `eac-libc: readlink /proc/self/fd/19 -> .../kernel32.dll` etc. (kernelbase, msvcrt, version,
    d3d12, NLS files): the module's mmap hook resolves every mapped file now (it could not before).
    The 64-line cap ran out at log line 78038, before eossdk loads (82459), so whether it saw eossdk is
    unknown. No `glibc syscall(` line: the module did not call syscall() in this run.
    After the verdict the module reads /proc/self/maps again and again through the stand-in's raw
    open/openat, which passed it to linprocfs: device always 00:00 (linprocfs_doprocmaps prints
    literal 0, 0), 16-digit addresses, anonymous memory with an offset, no [stack], memfd mappings
    unnamed, and FreeBSD's /lib/libc.so.7 under its real name (ntdll's own faked maps has hidden it as
    lib_c since PLAN 14; only the module's ntdll-served syscalls got that).
    Fix (stand-in, used by ntdll too): proc_maps_fd() from KERN_PROC_VMMAP, Linux task_mmu.c format
    (%08lx addresses, name in column 73), s/p, files with st_dev decoded as glibc major()/minor() (the
    shim's and our stat() hand out FreeBSD's st_dev unchanged, so maps and stat agree; on ZFS the
    numbers are large), anonymous offset 0 / 00:00 0, [stack], guard entries dropped, memfd objects the
    stand-in loaded as "/memfd:<name> (deleted)" with the memfd's dev/ino (range/name/fstat taken at
    dlopen: the generator also runs in the SIGSYS handler), libc -> lib_c except the stand-in;
    readlink of the maps fd gives /proc/<pid>/maps. Exported eac_proc_maps_fd; ntdll's
    linux_proc_maps_fd calls it first. readlink log: each distinct target once, up to 256.
    Test tests/eac_proc_maps.c: PASS (7 checks); eac_proc_fd, eac_child_mode (plain, c6-shim-env),
    eac_libc_linkmap still PASS.
    Outside Proton: the hostname (abyssbsd) does not resolve (/etc/hosts has only localhost): Wine logs
    `getaddrinfo Failed to resolve your host name IP`; P2P/host-address code can trip on it. Owner fix:
    add the name to the 127.0.0.1 / ::1 lines. Steam side looks fine: `SteamAPI_Init(): Loaded
    steamclient64.dll OK`, Steam ID cached (the `[API loaded no]` line is normal in Proton logs).

86. **2026-12-26: package _45: EAC's module got FreeBSD errno numbers and shim aborts from its socket calls; its network traffic was invisible.**
    No new run on _44 yet; worked from the _43 log and the shim source (shkhln/libc6-shim master).
    _43: in the module, only expected misses (/run/host/os-release, /lost+found,
    /sys/class/block/default/device/model: "default" is the ZFS root dataset name, a Linux ZFS root
    gives the same). Between eossdk's mapping and the verdict only rsaenh.dll and EOS boot; the
    SYSTEM_PERFORMANCE_INFORMATION fixme is upstream's one-time message (data is returned). The
    bootstrapper reads /tmp/eac_wine_pid_* (349th try), unlinks it, then uses Linux socket fd 0x34
    (O_NONBLOCK on/off, closed 170 ms later) with no log: the module's network calls go through
    libc6-shim, which the Wine log cannot see.
    Shim gaps found (src/util.c, src/libc/sys/socket.c):
    - native_to_linux_errno() maps 4 values (EAGAIN, ENOSYS, ETIMEDOUT, EINPROGRESS, "TODO: anything
      else?"): every other FreeBSD errno > 34 reaches Linux code raw (ECONNREFUSED 61 = Linux ENODATA,
      ECONNRESET 54 = EBADE, EHOSTUNREACH 65 = ENOPKG, ENOTCONN 57 = EBADSLT, ...).
    - getsockopt(SO_ERROR) returns the FreeBSD errno value as data (refused non-blocking connect: 61).
    - set/getsockopt: IPv6 options sent to IPPROTO_IP; IP options other than RECVTOS/MTU_DISCOVER
      and TCP options other than NODELAY/KEEPIDLE/KEEPINTVL PANIC (abort the process).
    - our netfix itself set errno = FreeBSD ENOPROTOOPT (42 = Linux ENOMSG) and ENOSYS (78 = ENOTUNIQ),
      and returned raw errnos from its FreeBSD syscalls; the stand-in's lnx_errno() turned every
      network errno into EINVAL.
    Fix: netfix handles Linux SOL_IP/SOL_IPV6/SOL_TCP itself (TOS, TTL, MTU_DISCOVER->DONTFRAG,
    RECVTOS, multicast TTL/LOOP; IPv6 hops, V6ONLY, TCLASS, DONTFRAG at IPPROTO_IPV6; NODELAY, MAXSEG,
    CORK->NOPUSH, KEEPIDLE/INTVL/CNT; Linux-only tuning accepted; unknown -> Linux ENOPROTOOPT 92,
    logged), SO_ERROR value translated, Linux errnos everywhere (sys_lnx). Stand-in: full network
    errno table; shim_errno_fix() after each wrapped shim call (connect, send, recv, and new read,
    write, writev, socket, poll@GLIBC_2.2.5, epoll_wait@GLIBC_2.3.2): FreeBSD 35..97 -> Linux (38 kept:
    the shim's own ENOSYS). Done per call, not in __errno_location (declared const in glibc: code may
    keep the pointer across the call). Log: `eac-libc net: getaddrinfo(host, port) = r first ip:port`,
    `eac-libc net: connect(fd, ip:port) = r errno ...`, send/recv failures (up to 128 lines).
    Test tests/eac_net.c: PASS (14 checks; installed _44 fails IP_TTL, IP_RECVERR, SO_ERROR, connect
    errno). All earlier stand-in and netfix tests still PASS (proc_fd, proc_maps, child_mode x2,
    linkmap, netfix exec/threads/traceme x2/linuxchild).
    Next run on _45: the `eac-libc net:` lines show where the bootstrapper's and the game module's
    connections go and how they end.

87. **2026-12-26 17:06: NIGHTREIGN on _45: EAC's own launcher log says "301 Easy Anti-Cheat successfully loaded in-game"; EOS still "client not available". So the break is the in-game EAC module -> EOS hand-off (package _46).**
    anticheatlauncher.log (prefix AppData/Roaming/EasyAntiCheat/<product>/<deployment>/): System name
    'linux64', module CDN 304, "Starting Wine module mapping, Wine version: 11.0", "Launcher finished
    with: 301, 'Easy Anti-Cheat successfully loaded in-game'" at 22:05:25.203; EOS boots 22:05:26.156
    (no race). The module checks every mapped file by fd, including
    `/proc/self/fd/98 -> .../eossdk-win64-shipping.dll` (the _43 fix reaches EOS). No `eac-libc net:`
    and no raw socket syscalls: EAC's networking is the bootstrapper's Windows side (winsock/schannel),
    same as Linux; the _45 socket fixes are right but not the blocker.
    Differences EAC could see, fixed:
    - map_file_into_view(): read-only PE sections were MAP_SHARED + PROT_READ on non-Linux, MAP_PRIVATE
      + RW on Linux. EAC's mmap hook saw other flags for eossdk's sections, and /proc/self/maps showed
      them shared ('s'). FreeBSD now takes the Linux branch (private file mappings follow the file
      until written, as on Linux). Staged check: cmd.exe/kernel32 sections r--p/r-xp/rw-p, no r--s.
    - EAC's in-game module is loaded from fd 4, a memfd the bootstrapper creates in the game through
      ntdll's Linux syscall 319; ntdll called FreeBSD memfd_create, whose kernel drops the name
      (uipc_shm.c `name __unused`), so readlink fd 4 / maps said "/memfd: (deleted)" where Linux says
      "/memfd:<EAC's name> (deleted)". ntdll's 319 now notes the name with the stand-in
      (eac_note_shm).
    - wineserver's anonymous mappings (memfd "wine-mapping", server/mapping.c) were nameless too:
      ntdll notes fd + range when it maps an unnamed shm fd (pe_file_mmap), so readlink and maps show
      "/memfd:wine-mapping (deleted)" with the memfd's dev/ino.
    - readlink of other fd types as Linux names them: kqueue (the shim's epoll) anon_inode:[eventpoll],
      eventfd, timerfd, inotify, pidfd; an unlinked file "/ (deleted)"; anything else
      anon_inode:[fdN,typeT] (type logged).
    Tests: eac_proc_fd (+kqueue, eventfd) PASS; eac_proc_maps (+8a/8b noted wine-mapping range) PASS;
    all other stand-in/netfix tests PASS; staged _46 runs topdown_alloc and bluetooth_no_radio in a
    fresh prefix: PASS.

88. **2026-12-26 17:35: NIGHTREIGN on _46: same verdict; EAC's in-game module memfd (fd 4) still unnamed: the name is lost across the child's exec. Package _47 + kmod/kernel-patches/ patches + a Linux reference log.**
    _46: bootstrapper-side memfds named (`/memfd:cdfdabfb-... (deleted)`), game fd 4 `/memfd: (deleted)`.
    Cause: the bootstrapper forks, the child runs memfd_create (ntdll 319, noted in that process's
    stand-in), then execs the game: the fd survives, the note does not, and FreeBSD's kernel never had
    the name (uipc_shm.c `name __unused`).
    Fix in userland (_47): stand-in eac_memfd_env() lists live inheritable noted memfds as
    "fd:ino:name;"; netfix's re-exec wrapper passes EAC_STANDIN_MEMFDS; a stand-in constructor takes
    them back when the fd holds the same inode. Kernel-provided names ("memfd:x" in kf_path/kve_path)
    are used first when present. Test eac_netfix_exec (extended): PASS (_46 FAIL); eac_net check 4
    made deterministic (connected UDP to a closed port leaves ECONNREFUSED pending; a refused TCP
    connect to localhost fails inside connect() on FreeBSD). All stand-in/netfix tests PASS.
    Kernel (new kmod/kernel-patches/, applied by the owner to /usr/src, every line commented):
    patch-memfd-names.diff keeps memfd_create names (shm_memfd_name, freed in shm_drop; sys_shm_open2
    copies the user string in, linux_memfd_create already passes a kernel one) and reports them in
    kinfo_file/kinfo_vmentry; patch-linprocfs-maps-dev.diff prints va_fsid as linux_encode_major/minor
    instead of 0:0. Both apply to ath10k-lkpi-fixes; linprocfs.ko builds -Werror; uipc_shm.c compiles
    -Werror. kmod/kernel-patches/tests/memfd_names_test.c: stock kernel FAIL (expected); patched kernel not booted.
    Linux reference (Proton issue #8751 attachment, Steam Deck, GE-Proton11-15, online works):
    same process layout (bootstrapper, game process loading nightreign.exe, steam_api64,
    steamclient64, EOSSDK), same `[S_API] SteamAPI_Init(): Loaded ... OK` and `[API loaded no]`, no
    EAC DLL loaded there either (the hand-off is in memory on Linux too). On Linux the game has 2
    `sigsys_handler handling native syscall` lines (we emulate thousands: EAC's raw Linux syscalls)
    and breakpoint exceptions (80000003) handled by nightreign.exe's own vectored handler 47+ s in
    (a running match; our runs stop at the menu). No EOS channel in that log, so it cannot show the
    hand-off itself. DLLs only on ours (cryptnet, msasn1, wldp) load after the verdict.

89. **2026-12-26: Hearth friends menu + friend join without Valve's client; Hearth's online-check coverage; upstream versions.**
    Friends (launcher/apps/hearth/src/ui/friends.rs, play.rs; hearth-steamclient interfaces.rs):
    clicking a friend's picture (or right-click on the row) opens Steam's friend menu inline: Send
    Message, Join Game (joinable presence), Launch <game> (in a game, not joinable), View Steam Profile
    (steamcommunity.com/profiles/<id>), with "not installed" when the game is missing. Join no longer
    opens steam:// links (needed Valve's client): Hearth finds its own install of the friend's appid
    and starts it with the friend's connect string on the command line (rich presence connect,
    steam://joinlobby -> `+connect_lobby <lobby>`, steam://connect / ip:port -> `+connect a:p`,
    steam://run/<appid>//<args>/ -> args), plus HEARTH_LAUNCH_COMMAND_LINE, which Hearth's
    steamclient now returns from ISteamApps::GetLaunchCommandLine (was unanswered). Through Valve's
    client the join becomes steam://run/<appid>//<args>/. Chat invites take the same path. Game
    already running: a notice (Hearth cannot hand a join to a running game yet: needs a link poll in
    the in-game steamclient, 48). cargo check clean for the changed code (old collapsible-if warnings
    in chat code untouched); tests: 113 hearth + 44 steamclient pass, new join_strings test.
    Online coverage (steamclient logs): NIGHTREIGN asks only ownership/SteamID/stats/input and never
    a login ticket -> it decides offline before any Steam login (EOS anti-cheat verdict comes first);
    Helldivers 2 (01:59 run) gets BLoggedOn=1, GetAuthSessionTicket (cb 163), GetAuthTicketForWebApi
    (cb 168): Hearth's Steam side works there; its "must be started from Steam" message did not come
    from that run (likely a launch outside Hearth's steamclient). EOS login paths are covered by
    Hearth: Steam tickets (GetAuthSessionTicket, GetAuthTicketForWebApi, RequestEncryptedAppTicket,
    GetEncryptedAppTicket) and Epic exchange-code launches with the full Legendary/Heroic argument set
    (-AUTH_*, -epicapp, -epicovt, -EpicPortal, user/locale/sandbox). The open EAC/EOS item is Proton's.
    Upstream: ours cachyos-11.0-20261015; CachyOS has 20261203-slr, 20261204-slr (and a 20261221
    nightly); Valve proton-11.0-3 (2026-11-24); GE-Proton11-20 (2026-12-26). Rebase = plan 48/49.

90. **2026-12-26 18:23: NIGHTREIGN on _47: EAC module memfd now named in the game (`/memfd:9087e740-... (deleted)`, via EAC_STANDIN_MEMFDS); EOS still "client not available". Package _48 + Hearth joins into running games.**
    Linux log's 2 `sigsys_handler handling native syscall`: Wine letting EAC's Linux module (code
    above 0x7000...) make native syscalls after the first trap; ours emulates them; not a gap.
    New lead: EAC's in-game hooks are found by name in what it takes for glibc (our stand-in): it
    hooked mmap only, and the stand-in exported no pread/pread64/mprotect/munmap. Wine reads PE
    sections with an unaligned file offset (eossdk .text +0x400) by mprotect + pread, which on Linux
    are glibc's (hookable) and here went to FreeBSD's libc. _48: stand-in exports pread/pread64 (one
    function, as glibc), mprotect, munmap @GLIBC_2.2.5 (mmap64 now an alias of mmap, as glibc);
    ntdll's map_file_into_view read fallback uses them; eac_dump_hooks lists them (the next +seh run
    shows whether EAC patches any). All 10 stand-in/netfix tests PASS; staged Wine runs a fresh prefix.
    Hearth: joining a friend whose game is already running queues the join on the game's link
    (steamlink.rs queue_join; `join` request); the in-game steamclient polls once a second
    (joins.rs) and posts Steam's callback 333 GameLobbyJoinRequested_t (lobby) or 337
    GameRichPresenceJoinRequested_t (connect, char[256]). Tests: joins parse/layout (steamclient),
    joins_go_to_their_game_once (hearth), 114 hearth + 46 steamclient pass. Not done: inviting a
    friend from Hearth (needs the game's SetRichPresence forwarded to Hearth first).

91. **2026-12-26: version 49 in progress: rebase onto CachyOS 20261204 + GE-Proton patches (work copy ~/src/port49, WRKDIRPREFIX ~/src/work-49; the live port stays at _48 until 49 builds and passes).**
    Upstream: wine-cachyos tag cachyos-11.0-20261204-proton + release
    proton-cachyos-11.0-20261204-slr-x86_64 (distinfo updated in the copy). Our patches rebased by a
    three-way merge (tools/rebase3.sh: base = old .orig, ours = old patched, theirs = 1204): 21 of 22
    Wine files clean; signal_x86_64.c had 2 conflicts: upstream moved the syscall-frame setup into
    handle_syscall_opcode() (same code), so sigsys_handler keeps our FreeBSD no-TEB guard and calls
    upstream's helper. Launcher patch-proton: 2 conflicts (upstream dropped the "no NVIDIA -> disable
    nvapi" appid block, which we had only extended with 'nova'; upstream prepend_to_env_str for
    lsteamclient=d combined with our wine-preloader existence check). make patch on a fresh 1204
    extract: all 22 Wine + 3 launcher patches apply. Baseline build (1204 + ours): builds and packages
    (~/src/packages/proton-builds/49/proton-cachyos-11.0.20261204-baseline.pkg; rtld skipped there: the
    copy lacked ../../rtld, now a symlink); staged: stand-in proc_fd/proc_maps/net/netfix_exec PASS,
    topdown_alloc and bluetooth_no_radio PASS in a fresh prefix. Hand-port check of the important GE
    conflicts: secur32 incomplete-record fix and ACE SamSs already in 1204; ACE DriverInit kernel
    return address already present as call_driver_init (GE's version would duplicate it).
    GE-Proton11-20 (commit 3285213, 2026-12-25): tools/ge_list.py replays GE's Wine patch order (1123
    files); tools/ge_sort.sh tries each in order on 1204+ours: 154 already in CachyOS, 348 apply, 621
    conflict (mostly GE's Wayland and custom series building on GE's own earlier patches). Kept 194
    (files/ge/, README with source, license, method): clean patches minus every member of a series
    with conflicts (ge-video-rework, proton-ds5-haptic, em-fixups, wine-wayland,
    wineland-child-rendering) and 8 that depend on them; post-patch applies them after ours, as
    tested. Left out: wine_host_block_envvar (anti-cheat host blocking). Duplicates of ours:
    eac_60101_timeout, server close_handle. To hand-port later: ACE anti-cheat ntoskrnl/samss, secur32
    schannel incomplete-record fix, DualSense/Switch Pro series, Wayland series.

92. **2026-12-26 21:04: package 11.0.20261204_49 built and tested (CachyOS 20261204 + our FreeBSD patches + 186 GE-Proton patches); live port updated.**
    GE patches that did not build, owner policy A/B/C/D, all C for now (files/ge/dropped/, README):
    0067 wineopenxr (needs GE's wineopenxr sources and a VR runtime; VR is the owner's 2027 goal,
    roadmap item 10); 0016/0017 GE-only -Werror cleanups deleting variables CachyOS still uses;
    0139, 0143, 0157, 0158 need fields of GE's display-scaling series (client_surface content_rect,
    x11drv_client_surface opengl, scaled_surface contents), revisit with the Wayland/display series
    (v51); 0116 ARC Raiders Reflex crash fix needs GE's managed swapchains, our own version planned
    (v50). 0113 winemidisynth kept with its configure.ac context refreshed (0067 line removed).
    Lesson: reversing one patch in a work tree where later patches touched the same lines leaves it
    inconsistent; drop from files/ge, re-check the whole set on the git tree, rebuild clean.
    Tests on the staged package: stand-in/netfix 10/10 PASS; private rtld in use; fresh prefix:
    topdown_alloc, bluetooth_no_radio, read_process_memory PASS (16.8 us/read with procvm). First
    prefix start logs `ntoskrnl ServiceMain Failed to load win32k.sys` (c0000135: GE's default-driver
    stub starts before wineboot copied it); second start: 0 err lines.
    Build note: the 49 work tree is ~/src/work-49 under ~/src/port49 (the copy); the first rebuild
    from the live port path is a full build (new WRKDIR), then rebuild-port.sh is incremental again.

93. **2026-12-26 21:09: NIGHTREIGN on 11.0.20261204_49: runs, EAC 301, EOS still "client not available". EAC hooks only mmap and r_debug_state, not the new pread/mprotect/munmap: the _48 pread theory is ruled out. Version 50 started.**
    Hook dump (+seh): stand-in mmap@GLIBC_2.2.5 (== mmap64) "<- patched (jmp)", rtld r_debug_state
    patched; pread/mprotect/munmap exported but untouched.
    0116 (ARC Raiders Reflex crash): GE's own text says managed swapchains come from its wineland
    child-rendering series, not in our build, so the null host swapchain cannot occur here: closed,
    no D-patch needed.
    50 diagnostic: ntdll virtual.c eos_image_diff(): after the EOS SDK header is mapped, each later
    DLL mapping compares every EOS section in memory with the file, masking base relocations and the
    IAT; logs `eos image: <section> N of M bytes differ` only when counts change (max 12; +seh;
    pages checked with mincore). Test tests/eos_image_diff.c (a game DLL renamed
    eossdk-win64-shipping.dll, one .text byte flipped): 0 after load, 251 .data bytes after the
    DLL's own init, then exactly `.text 1 of 278233 bytes differ: +0x1010 c4->3b`.
    Build-system bug found: FreeBSD patch(1) makes .orig backups by default; GE patches applied
    with fuzz overwrote our pristine .orig files, so `make makepatch` produced 263 patch files with
    GE hunks baked in (and they were synced to the live port). Repaired: the 13 overlapping patches
    from the clean archive, the 9 GE-free ones regenerated, virtual.c rebuilt from the tarball's
    pristine file + our clean patch + a three-way merge of only the new code (tools/
    extract_file_hunks.py); both ports back to 22 clean patches. Fix: the GE loop now runs
    `patch -V none` (no backups). Rule: never run makepatch on a tree with GE applied unless the
    .orig files are known pristine.
    Package 11.0.20261204_50 built from a clean extract (22 FreeBSD + 186 GE patches, -V none):
    stand-in/netfix 10/10 PASS, private rtld in use, fresh prefix topdown/bluetooth/
    read_process_memory PASS, eos_image_diff test reports the flipped .text byte, second start
    0 err lines. Also in 50: launcher patch-proton uses utilities.is_driver_loaded() for the
    1204 nvapi check (it read /proc/modules: `Error: unable to check /proc/modules for NV driver
    presence` in the HD2 log; harmless on NVIDIA, wrong for AMD/Intel BSD machines).
    HD2 on 49 (21:17): EAC 301; Hearth steamclient BLoggedOn=1, tickets 163 and 168; then an EAC
    GUI error "must be launched from Steam" (owner). Not in EAC's localization strings (only the
    generic `Launch Error: {0}`) nor visible in the packed game binary: the reason text comes at
    run time (EAC in-game client / backend). The run's PROTON_LOG had the next launch option glued
    on (`+process  +module VKD3D_DISABLE_EXTENSIONS=...`), so +eos/+module were off. Next: exact
    dialog text from the owner; an HD2 run with +seh,+process,+eos,+module.

94. **2026-12-26 22:29: NIGHTREIGN on _50: the EOS image diff shows EAC does not patch EOS code. Package _51 adds a log of every GetProcAddress the EOS SDK makes; Hearth env lines fixed; anti-cheat study written.**
    eos image (+seh): .text never differs; .rdata 8 bytes at +0x117a2d0 (one pointer: the loader's
    control-flow-guard slot); .data 6 bytes at +0x1197100 at load (security cookie), then thousands
    as EOS runs. So the in-game EAC client does not install itself into EOS by patching it.
    Before the verdict the EOS thread calls GetModuleHandle(ntdll/kernel32) repeatedly and
    LdrGetDllFullName: function lookups, whose names +module does not show.
    _51: ntdll loader.c logs `EOS GetProcAddress <module> <name> -> found|NOT FOUND` for lookups
    with the EOS SDK in the first 6 stack frames (+eos). Real eossdk loaded alone: VirtualAlloc2FromApp,
    NtAllocateVirtualMemoryEx, both found. Patch updated with tools/regen_patch.sh (pristine
    tarball + our patch + GE hunks as base, 3-way merge of the new lines; tools kept in
    .claude/skills/proton-freebsd-debug/scripts/, paths assume ~/src/port49).
    Hearth: parse_env took `PROTON_LOG=+seh,+process  +module VKD3D_DISABLE_EXTENSIONS=...` as one
    PROTON_LOG value (HD2 run). Now a line with more than one KEY= word is split like Steam launch
    options (quotes kept together); a stray word is an error naming it; one value with spaces on a
    line (`B = two words`) still works. hearth-runners tests 27 pass.
    Study: .claude/skills/proton-freebsd-debug/reference/anticheat-checks.md (anti-cheat families,
    EAC observed checks with FreeBSD status, BattlEye/NetEase/ACE/VAC/TPM, AWACY vs the owner's 938
    games: 49 with anti-cheat; Farlight 84 Denied; Infinity Nikki Broken on Linux; HD2 is EAC, AWACY
    outdated). Library cross-check: python against library.sqlite3 (owned games) + AWACY games.json.

95. **2026-12-26: package _52 + Hearth anti-cheat features.**
    _52: netfix logs which variables EAC passes to the game process (names only; values can hold account
    data) and keeps WINEDEBUG if the exec dropped it (HD2's game process logged no Wine traces in the
    _51 run). Hearth: anticheat_db.rs (AreWeAntiCheatYet games.json cached in ~/.cache/hearth/anticheat,
    refreshed weekly; lookup by Steam/Epic id or title; advice: Supported/Running/Broken/Denied,
    kernel-driver anti-cheats, VAC needs Valve's client); game page "Anti-cheat" block (advice, link,
    EAC launcher's last result, EOS SDK's last anti-cheat line from the newest Proton log, "Start with
    anti-cheat logging" = PlayDebug with PROTON_LOG=+seh,+process,+eos,+module for one run); doctor:
    procvm/procvm_linux modules, hostname resolves, stale /tmp/eac_wine_pid_* files; parse_env splits
    Steam-style multi-variable lines. Tests: hearth 117, hearth-runners 27, anticheat_db 3.

96. **2026-12-26 23:09-23:10: NIGHTREIGN and HD2 on _52: both games get the same environment; Valve's launch-context variables are missing. Package _53 + Hearth sets them.**
    `eac-netfix: game environment: 159/161 variables; present: WINEDEBUG WINEPREFIX WINEDLLOVERRIDES
    SteamAppId SteamGameId STEAM_COMPAT_* PROTON_EAC_RUNTIME HEARTH_STEAMCLIENT_LINK HOME; missing:
    SteamClientLaunch SteamEnv SteamOverlayGameId LD_PRELOAD` (both). Valve's client sets
    SteamClientLaunch=1, SteamEnv=1, SteamOverlayGameId=<appid> for every game it starts; HD2's EAC says
    "must be launched from Steam". Hearth (launch.rs, its own-client path, which already drops UMU_ID)
    now sets the three (user settings win): Hearth's client is that game's Steam client (Valve session,
    ownership, tickets). Not set for plain direct launches without a Steam client.
    NIGHTREIGN again: `EOS GetProcAddress (no module) "" -> NOT FOUND` in the same millisecond as
    "Anti-cheat client not available"; EOS Connect login succeeds. _53 logs, for that case, the raw
    handle and name pointer, the handle's memory (NtQueryVirtualMemory: image / mapped section /
    private, protect) and first 16 bytes, and 8 caller frames marked when inside the EOS SDK.
    Owner asked about a Hearth-made anti-cheat runtime: no; a replacement for EAC/BattlEye's signed
    client is what cheats do, gets accounts banned, and NetEase/ACE have no separate runtime.

97. **2026-12-26: version 54 (no new Proton package; tools, upstream, study).**
    - `.claude/skills/proton-freebsd-debug/scripts/package-tests.sh [files dir] [wine tree]`: builds and
      runs every port regression test (12 native stand-in/netfix tests, 4 Windows tests, second-start
      err: check). Staged _53: 17 passed, 0 failed. Run it before handing out any package.
    - libc6-shim upstream patch (`upstream/libc6-shim-errno-sockopt.diff`, against shkhln/libc6-shim
      2e3a804, local branch in ~/src/upstream/libc6-shim, not sent): full FreeBSD<->Linux errno table
      (49 values; was 4), SOL_IPV6 options went to IPPROTO_IP (now IPPROTO_IPV6), SO_ERROR value
      translated. Test `upstream/libc6-shim-errno-sockopt-test.c`: patched shim PASS (connect refused
      errno 111, SO_ERROR 111, IPV6_V6ONLY set/get); installed shim FAIL (61, 61, setsockopt -1). Our
      stand-in already fixes these for EAC; upstream helps every libc6-shim user.
    - OpenBSD/NetBSD study: `.claude/skills/freebsd-gaming-ports/reference/bsd-family.md`.
    - Not done in 54: retests of Marvel Rivals / Strinova / ARK (need owner runs), GE controller
      series (moved to 55).

98. **2026-12-26 23:34-23:36: _53 runs. NIGHTREIGN: EOS passes kernel object handle 0xE08 as a module. Package _55 logs its type and name.**
    `EOS GetProcAddress: handle 0000000000000E08, name ... (len 0)`; memory at 0xE08: free; frames:
    ntdll LdrGetProcedureAddress+0x550 <- kernel32 get_proc_address+0x13d <- kernel32 GetProcAddress+0x26
    <- EOS SDK (4 frames), right before "Anti-cheat client not available". No easyanticheat*.dll is
    loaded in any process (runtime v2/lib64 has easyanticheat_x64.dll/.so; EOS SDK has no such string).
    _55: NtQueryObject type + name of that handle at the failing lookup. HD2: game environment still
    lacks SteamClientLaunch/SteamEnv/SteamOverlayGameId: ~/.local/bin/hearth is from 18:22, the PLAN 96
    Hearth update was not installed. HD2's prefix has the Windows EAC service registered
    (EasyAntiCheat_EOS, demand start, never started in the run): not the cause.

99. **2026-12-26 23:50-23:51: _55 runs (Hearth update installed). Package _56: wineserver handle tracer, netfix WINEDEBUG/fd 2 log.**
    NIGHTREIGN: same `GetProcAddress(0xE08, "")` (same value in every run, so deterministic);
    NtQueryObject on it: STATUS_INVALID_HANDLE (0xc0000008): 0xE08 is not a handle in the game
    process either, and not on its command line. Next question: in which process is 0xE08 a handle
    (start_protected_game's? an inherited handle on Windows that our exec-based start does not carry?).
    _56 server/handle.c: `WINESERVER_TRACE_HANDLE=<hex>` logs every create/close of that handle value in
    any process with object type and name (tested: 0x40 -> Event/Section lines). Hearth's "Start with
    anti-cheat logging" sets WINESERVER_TRACE_HANDLE=0xe08.
    HD2 with Hearth's Steam variables (SteamClientLaunch, SteamEnv, SteamOverlayGameId present): still
    the dialog. Its game process (0254) ran 113265-113294 and made normal Steam calls through Hearth
    (BLoggedOn=1, tickets 163/168, GetDLCCount), but logged 723 lines, all vkd3d/nvapi (written through the
    Windows stderr handle), and no Wine lines at all although WINEDEBUG is present: so what HD2's EAC
    does in-game is invisible. _56 netfix logs the WINEDEBUG value the game gets vs ours (channel names
    only) and what fd 2 is at the exec. Package tests 17/17; hearth tests 117.

100. **2026-12-27 00:15-00:17: _56 runs. 0xE08 is a constant in the EOS SDK: EOS asks EAC's in-game client through a GetProcAddress hook that EAC never installs. Package _57.**
    wineserver trace: 0xE08 was never a handle in the game before EOS's lookup (created later as
    unrelated Events/Mutants). EOS SDK disassembly (eossdk-win64-shipping.dll, image base 0x180000000):
    `1803bec61: mov $0xe08,%ecx; call 0x180b0d100`, result cached at 0x1811b8cf8; 0x180b0d100 converts a
    wide name to UTF-8 and calls `*0x180e6e220` = import KERNEL32.dll GetProcAddress with module 0xE08.
    A real GetProcAddress can never resolve that: the call is meant for a hook (EAC's in-game client
    replacing that import, or GetProcAddress itself) that recognizes the magic module 0xE08 and hands
    EOS the client's entry points. Our frames show the plain kernel32 -> ntdll path: no hook. All 8
    EOS sections were mapped through the stand-in's mmap (EAC sees them); right after the EOS mapping
    EAC reads /proc/self/maps, then never calls mprotect (no attempt to patch). The image diff (PLAN
    93) masks the IAT, so it could not show this. Runtime easyanticheat_x64.dll is the legacy
    CreateGameClient bridge, not used by EOS.
    HD2: its bootstrapper logs normally (4472 lines) but HD2's EAC module starts the game with
    WINEDEBUG=-all (netfix: `game WINEDEBUG same: -all (ours -all)`), NIGHTREIGN's does not.
    _57: stand-in logs the /proc/self/maps lines over the EOS image (first two reads; tested natively);
    netfix `EAC_NETFIX_WINEDEBUG=<channels>` replaces the game's WINEDEBUG (opt-in, logging only),
    set by Hearth's debug button. Hearth: ISteamFriends::InviteUserToGame -> link `invite` ->
    CMsgClientInviteToGame (hearth-steam invite_to_game); tests: hearth 118, steamclient 46+1.
    Package tests 17/17. Noticed: maps dev field prints FreeBSD's 64-bit fsid split glibc-style
    (`595fb82c:de55a60`), Linux shows short `00:2a`: check against what stat() reports through the shim.
    58 first check (2026-12-27): maps dev/ino AGREE with the stand-in's stat64@GLIBC_2.33 for kernel32.dll
    and eossdk-win64-shipping.dll (gnu makedev of the maps major:minor == st_dev). Only the width differs
    from Linux (major <= 0xfff, minor <= 0xfffff there). Side note: libc6-shim's own stat64@GLIBC_2.33
    aborts ("shim_stat64 is not implemented"); the stand-in exports its own, so EAC is not affected.

101. **2026-12-27 01:17-01:28: _57 runs (Hearth with invites installed). NIGHTREIGN unchanged; HD2 now
    passes Steam init (no "launch from Steam" dialog), black screen, exits after ~50 s.**
    NIGHTREIGN maps over EOS (eac-libc block, 118406.9 and 118467.7): header page file-backed, then
    anonymous `rw-p` reservation; after load .text/.rdata/.data/.pdata anonymous, only the 0x127f000
    section file-backed. Same as Linux Wine: EOS's sections sit at 0x200-aligned file offsets (.text
    +0x400, .rdata +0xe6c600), map_file_into_view's mmap fails EINVAL on Linux too and Wine read()s
    them into anonymous memory; the `rw-p` reservation is upstream (`unix_prot &= ~PROT_EXEC` in
    map_view). So the maps text is not the difference. In the game process EAC reads /proc/self/maps
    exactly once at load: during Wine's (failing) mmap of EOS .text at +0x400, right after readlink
    of the fd (EOS-specific: no read for other DLLs); the second read (118452) is at an xaudio2 load.
    Errno seen by EAC's mmap hook: EINVAL 22, same number on both systems. eos image diff: .text never
    changed; the only non-relocation change in .rdata (+0x117a2d0, two export-table RVAs) is our own
    +eos tap (EOS_Logging_SetCallback/SetLogLevel). EAC modifies nothing in EOS before the 0xE08 lookup
    (118411.114). Open: what EAC's hook does with the failed .text mmap on Linux; only a Linux log
    (same channels) can show it.
    HD2 (game pid 0250): game WINEDEBUG replaced by EAC_NETFIX_WINEDEBUG as planned (EAC set -all).
    SteamAPI init works through Hearth (steamclient-553850.log: link hello, BLoggedOn=1,
    GetAuthSessionTicket, callbacks 1101 and 163, ReadP2PPacket); D3D11 + D3D12 devices created
    (119003-119010), NvAPI init, xinput, GameInput; no swapchain ever created (black window). At
    119051.13 the main thread unloads xinput and steamclient64 (orderly shutdown), thread 0678 starts
    the crash reporter (crs-client) at 119051.68 and raises c0000409 at helldivers2.exe+0x134c031
    (119078.29). No EOS platform yet (no 0xE08 lookup): HD2 quits before EOS/EAC matter. 30 threads
    poll anti-debug classes (ProcessDebugPort/ObjectHandle/Flags, NtSystemDebugControl 5,
    SystemInformation 0x95/0xa3): normal for this game. Suspect: the 163 result. Hearth posts eresult
    2 (Fail) when Valve does not list the ticket, and nothing logged which one it was (Hearth's info
    log is filtered out). Steamclient now records "auth ticket N: B bytes, Valve listed it = 0|1" in
    the per-game log (tests 46+1 pass).
    Side finding: the NIGHTREIGN folder holds eossdk-win64-shipping.so, an aarch64 EOS build
    (libEOSSDK-LinuxArm64-Shipping.so): EAC stats it in its file scan; irrelevant on amd64.

102. **2026-12-27 02:06 / 03:06: _57 runs with the 58 Hearth lib. HD2 now reaches rendering; both games
    end at EOS's anti-cheat lookup. Package _59 watches EOS's GetProcAddress import slot.**
    HD2 (steamclient-553850.log): `auth ticket 1: 288 bytes, Valve listed it = 1` (and ticket 2), so the
    163 result was good; then GetAuthTicketForWebApi -> callback 168, GetPersonaName, nothing more.
    Proton log: this run had no EAC_NETFIX_WINEDEBUG (normal Play, not the debug button), so the game
    (pid 01c4) logged only vkd3d/nvapi. New vs 57: D3D12 swapchain created (121449.23, 1920x1080),
    images acquired at 121455.61 and 121456.57, NvAPI_Unload at 121457.79: orderly exit about 1 s after
    the first frames, no new crash data. HD2 ships EOSSDK-Win64-Shipping.dll (EAC launcher log: 301
    loaded in-game). The likeliest reason it quits is the same as NIGHTREIGN: EOS gets no anti-cheat
    client. Needs one debug-button run (+eos) to confirm "[AntiCheatClient] Anti-cheat client not
    available".
    NIGHTREIGN (03:06): unchanged: `GetProcAddress: handle 0xE08 ... (len 0)` at 124997.720, frames
    ntdll <- kernel32 x2 <- EOS, then "Anti-cheat client not available". In the game, EAC reads all of
    /proc/self/maps (about 13 KB in 4 KB reads) on a thread, interleaved with Wine loading later DLLs,
    right after EOS's header mapping.
    _59: virtual.c `eos_iat_watch` reads EOS's import directory from the file, finds the KERNEL32
    GetProcAddress slot, and logs the slot's first value and every change at each later DLL mapping
    (`eos iat: ...`, +seh, at most 16 lines). Expected: file thunk -> kernel32 (Wine's snapping). A third
    value means EAC patched it (and if it goes back to kernel32, Wine undid it); no third value means
    EAC never tried. Hearth steamclient logs `web ticket N: B bytes, Valve listed it = 0|1` for 168
    (tests 46+1).

103. **2026-12-27 03:26-03:36: _59 runs. HD2 reaches EOS's anti-cheat lookup too; EAC never touches EOS's
    GetProcAddress import. Steam had lost our tool. _60: Steam launches go through Hearth's bridge.**
    HD2 debug run (EAC_NETFIX_WINEDEBUG): `eos iat: KERNEL32 GetProcAddress slot at RVA 0xe70220`, first
    value 0x11851d2 (file thunk), then 0x6fffffb484e0 (kernel32 GetProcAddress, after wintrust.dll):
    nothing else up to exit. 126287.478 `GetProcAddress: handle 0xE08 ... (len 0)` (frames ntdll <-
    kernel32 x2 <- EOS), then the game keeps running (WinRT audio, winhttp) and exits cleanly at
    126304.45. steamclient-553850.log: auth tickets 1, 2, 4 listed = 1; `web ticket 3: 2560 bytes,
    Valve listed it = 1` (168 good); GetDLCCount = 0; then nothing. Failed EAC syscalls or dlsym in the
    game: none (only /lost+found, /run/host/os-release, block model ENOENT). Stand-in pread routing
    for unaligned sections was already in place (PLAN 90).
    Normal Steam: the steamrt64 client (linux-steam-utils in /opt/steam-utils, 2026-12-25) scans
    compatibilitytools.d inside its steam-runtime chroot; compatibilitytools.d/proton-cachyos was a
    symlink to /usr/local/proton-cachyos, which does not exist there, so the 03:33 session never
    registered Proton_CachyOS_FreeBSD (Dec 25's 32-bit session did). Steam then ran HD2's
    start_protected_game.exe natively ("cannot execute binary file", 03:33:33) and showed ELDEN RING
    greyed out. NIGHTREIGN was greyed because of a 1.1 GB optional update (depots 3515600, 3531720)
    that the owner started at 03:36. ELDEN RING's manifest was Hearth's Dec 18 install: no LastOwner/
    TargetBuildID/UserConfig.
    Fixes: tool folder replaced by a real folder (compatibilitytool.vdf, toolmanifest.vdf, run.sh ->
    lsu-linux-to-freebsd-env /usr/local/proton-cachyos/freebsd-run.sh); old symlink kept in ~/src.
    Hearth: `hearth steam-bridge -- <cmd>` (hidden) runs the game Steam starts (SteamAppId) with
    Hearth's steamclient keys only (HOME, PROTON_LOG_DIR, HEARTH_STEAMCLIENT_*, SteamClientLaunch/
    SteamEnv/SteamOverlayGameId) and Steam's command and env; no announce_playing (Steam does it);
    exit 97 when nothing started. freebsd-run.sh (_60) calls it for waitforexitandrun unless
    HEARTH_STEAMCLIENT_LINK (Hearth's own Play) or PROTON_NO_HEARTH_BRIDGE is set. Manifest writer
    emits Steam's key set; ELDEN RING manifest rewritten (backup ~/src/appmanifest_1245620.acf.hearth-backup).
    Tests: hearth 118, hearth-steam 46; dry run with /usr/bin/env shows all keys.

104. **2026-12-27 04:09: _60 run from Steam's Play button. The bridge works; online still fails (EAC).**
    last-launch.log: `Hearth Steam bridge: ... steam-bridge`, Hearth ran Steam's command with its
    steamclient (steamclient-2622380.log: ownership live, BIsSubscribedApp, stats, DLC 3531720 owned).
    No PROTON_LOG on that run, so the EOS line is not logged; the symptom is the same as from Hearth.
    The game froze on close (black window) and the owner ended it from the task bar; the KDE shell then
    died. Cause found on the desktop side: plasma6-kpipewire 6.8.4 (FreeBSD-ports, 2026-12-13) is
    built for Qt 6.12 while qt6-base/declarative are 6.11.3 (HyprBSD-snapshot repo); the task
    manager's window thumbnail loads it ("uses incompatible Qt library (6.12.0)"). Also Steam's Unity
    launcher updates for "steam.desktop" (no such entry) flooded plasmashell (214 MB/min); fixed with a
    hidden ~/.local/share/applications/steam.desktop. plasmashell now runs under `daemon -r -R 3`.

105. **2026-12-27: package _61, where EAC's hook should be (diagnostics, +eos).**
    Ruled out first: EAC never opens /proc/self/mem or uses process_vm_writev in the game (no such
    calls in the _59 HD2 or _57 NIGHTREIGN logs), so it does not patch read-only code past mprotect.
    _61 loader.c: when EOS loads, the first 16 bytes of kernel32/kernelbase GetProcAddress, kernelbase
    GetProcAddressForCaller, ntdll LdrGetProcedureAddress(ForCaller), kernel32 GetModuleHandleW and
    LoadLibraryExW are recorded, plus EOS's KERNEL32 GetProcAddress import slot; at the 0xE08 lookup
    each is logged `unchanged`/`CHANGED` (`eos hook check (at the lookup)`). WINE_EOS_HOLD_E08=<ms>
    (Hearth's debug button sets 15000): after the lookup, with the loader lock released, wait up to
    that long for any of them to change, then log again (`eos hold:`, `after hold`); the answer is
    unchanged (diagnostic: is EAC's client only late?). virtual.c: EAC's hooks dumped again at the
    1st, 10th, 40th and 150th DLL mapped after EOS. netfix lists WINE_EOS_HOLD_E08 among the game's
    variables. Hearth: debug button sets WINE_EOS_HOLD_E08=15000 (tests 118).
    Read: any CHANGED means EAC hooks somewhere we can now name; a change during the hold means a
    timing difference from Linux; nothing at all means EAC's client never decides to hook, and the
    question moves to what it checks first (Linux log).

106. **2026-12-27 05:03-05:08: _61 runs from Steam (bridge). EAC's client never hooks anything, even 15 s
    after EOS asks.** NIGHTREIGN (launch options with +eos and WINE_EOS_HOLD_E08=15000): at the 0xE08
    lookup (132245.028) kernel32/kernelbase GetProcAddress, ntdll LdrGetProcedureAddress, kernel32
    GetModuleHandleW/LoadLibraryExW all `unchanged`, EOS's import slot = kernel32 GetProcAddress; the
    same after the 15 s hold (132260.209). EAC's hooks at DLL #1, #10, #40 after EOS: still only the
    stand-in mmap and rtld r_debug_state (the libGLX_nvidia/glcore "patches" are the driver's own).
    So EAC's in-game client decides not to serve EOS; nothing is half-done or late. HD2 from Steam:
    Sony logo, then "must be launched from Steam"; its game process logged nothing (launch options
    without EAC_NETFIX_WINEDEBUG). NIGHTREIGN said the test character is corrupted and rewrote
    NR0000.sl2 and .bak at 05:08 (Steam Cloud wrote steam_autocloud.vdf at 05:06, first launch after the
    1.1 GB update): copy in ~/src/save-backups/.

107. **2026-12-27: 62, what EAC's in-game client does before EOS asks. Injection is fine; no hook is
    ever placed; Linux probe tool.** NIGHTREIGN _61 log, netfix ptrace trace of the launcher: right
    after the game's exec (rip at wine+0x1db8) the launcher makes three remote calls, each returning
    to 0x9 (SIGSEGV stop = call done): stand-in dlopen("/proc/self/fd/4", RTLD_LAZY) -> handle;
    stand-in dlsym(handle, "x") -> 0x267e6bb66; that function(blob, 0x328): the 808-byte blob holds
    EOS ProductId 3f9a344a..., SandboxId 0d3c59f9..., DeploymentId 79ef125f...; returns 0 after the
    client's start-up reads (dmi, cpuinfo, mtab, os-release, machine-id, /proc/net/route,
    /proc/modules); then registers restored, PEEK, PTRACE_DETACH, "301 loaded in-game". No EAC PE DLL
    is ever loaded in the game; no cross-process writes. kernel32 GetProcAddress in memory equals the
    file (48 55 48 89 e5 48 83 ec 60 48 83 e4 at RVA 0x184e0). Our eac_wine_pid hand-off matches
    starcitizen-lug's eac_60101_timeout.patch exactly (/tmp/eac_wine_pid_%X of getpid(), raw DWORD
    Wine pid, 0644, atexit + abort_process unlink). Nothing in our Wine answers 0xE08 (grep).
    Tool: tools/eac-probe/eac_probe.py (read-only; Linux /proc or FreeBSD linprocfs): diffs
    kernel32/kernelbase/ntdll/EOS executable sections and EOS's import table against the files after
    relocation, names the nearest export, prints where EOS's GetProcAddress import points and the
    non-file executable mappings. Self-tested on the files here (EOS slot RVA 0xe6e220, thunk
    0x1182cc2, same as the Wine log). A Linux run in the main menu shows where EAC hooks there.

108. **2026-12-27: 63, exit crash in EAC games; Steam launches get the debug logging.**
    NIGHTREIGN _61 exit: after NtTerminateProcess (132366.824) thread 01bc executes 0x34c57394b000
    (c0000005, execute): the target of EAC's jmp at rtld r_debug_state+1 (0x34c57395a091 + 5 -
    0xf096). EAC's trampoline page is gone by then and FreeBSD's rtld still calls r_debug_state while
    finalizing/unloading; the EAC launcher (0020) then exits with c0000005; the owner's 04:14 run froze
    there instead (black window). _63 server.c process_exit_wrapper: with the EAC stand-in preloaded,
    fflush(NULL), delete_eac_wine_pid(), _exit() (library finalizers skipped; Windows shutdown has run).
    Hearth: `hearth steam debug-next <appid>` marks the next Steam start of that game; the bridge then
    adds the debug button's environment once (PROTON_LOG, EAC_NETFIX_WINEDEBUG, WINE_EOS_HOLD_E08);
    launch::add_anticheat_logging shared with the button. Tested: flag applied once, then removed.

109. **2026-12-27 07:18-09:13: _63 runs. Same online failure; the exit fix works; the client sees
    every Wine process named "wine". _64: Linux process names.**
    NIGHTREIGN (Steam, debug-next): game 0274 played ~1 h 50 min and exited with code 0 (146990.89,
    no crash at rtld: _63 fix holds). EAC module updated this run (12 MB linux64 download, 112 s);
    still "301 loaded in-game"; at 140239.786 the 0xE08 lookup, everything `unchanged`, "Anti-cheat
    client not available". Correction to 108: the c0000005 that 0020 reports at the end is the
    bootstrapper's (01fc), not the exit crash: start_protected_game.exe crashes at 140236.089 (again
    140237.028, then exits c0000005) in MultiByteToWideChar(CP_UTF8) <- sp_game+0x1ac14 (std::string
    -> wstring) <- +0x24781, reading a non-canonical pointer 0x4ea1e269f3f0f207 from a std::string at
    object+0x2a8. Its log already says "Terminating with: 0" (12:20:24.601Z): shutdown path only,
    after the game started. HD2's bootstrapper exits 0 cleanly, and HD2 fails the same way, so this
    is not the online blocker (open, low priority). HD2 (07:15): game process logged nothing (no
    debug-next for 553850).
    New difference found: the in-game client reads /proc/<parent>/comm, cmdline, status and its own
    status (polled ~2100 times). Our fakes (ntdll linux_virtual_file, eac-libc proc_fake_text) take
    comm/Name: from p_comm = "wine" for every Wine process; on Linux Wine's set_process_name does
    prctl(PR_SET_NAME, exe basename), so the game is "nightreign.exe" and its parent
    "start_protected" (15 chars). FreeBSD has no way to rename p_comm, and setproctitle keeps one
    string, so /proc/<pid>/cmdline also lost the arguments (HD2's "--bundle-dir data --release").
    _64: env.c set_process_name also pthread_set_name_np(main thread, exe basename); rebuild_argv
    writes the NUL-separated argv to kern.proc.args.<pid> (same sysctl setproctitle uses; falls back
    to the title over kern.ps_arg_cache_limit); both fakes report the main thread's name
    (ki_tdname, else ki_comm) for comm and Name:. Ruled out this round: maps names over ZFS (paths and
    our dev:inode are there; EOS's unaligned sections are anonymous on Linux Wine too).
    Marvel Rivals (09:27, from Steam via the bridge): MarvelRivals_Launcher -> Marvel.exe (exits 1)
    -> Marvel-Win64-Shipping.exe loads EOSSDK; no start_protected_game; no +eos in that run.
    KDE: plasmashell hung again when Steam closed (main thread in a umtx wait, no D-Bus answer;
    log: Steam tray DBusMenu GetLayout flood and the kpipewire Qt 6.12 plugin); killed and restarted
    under daemon.

110. **2026-12-27 09:50-10:00: _64 runs (from Hearth). No change online; 65 = Hearth's Steam answers.**
    _64 installed (pkg time 1798382998). NIGHTREIGN, HD2 and Marvel Rivals started from Hearth (logs
    1833/119/168), not from Steam, so debug-next was not consumed (it only applied to the bridge).
    HD2: same 0xE08 lookup at 149571.982, "client not available", game exits 0 at 149598 (no Steam
    message this time). So _64's process names change nothing. Marvel Rivals (NetEase, EOS for
    services): steamclient-2767030.log ends `Get SteamInput006`, `Call SteamInput006::Init` (stub =
    0), then the game says it cannot initialize Steam; its UE and UniSDK logs are encrypted. HD2 also
    hit the InitFilterText stub. The games that pass online here are not EAC (Farlight 84 NetEase;
    Strinova, Infinity Nikki Tencent ACE): Hearth's Steam login and tickets work; EOS/EAC is separate.
    protonfixes: only ELDEN RING has a fix (DLC.bdt/.bhd), applied since 12-26; "UNKNOWN" is only the
    title lookup.
    65 (Hearth, no Proton package; 100x run, no commits by owner's choice): ISteamInput/
    ISteamController Init/Shutdown = 1; InitFilterText = 1 with FilterText passing text through
    (both forms, bounded, UTF-8 safe); GetInstalledDepots and GetAppBuildId from the appmanifest
    through the session (`depots=` key; build_id was always 0); BConnected = BLoggedOn;
    `hearth steam debug-next` applies to Hearth's Play too; new `hearth steam calls <appid>` lists the
    stubs a game hit (yes/no ones flagged) and its last Steam calls. Report:
    launcher/docs/steamclient-audit.md. Tests: hearth 122, hearth-steam 46, steamclient 50 + ABI 1.
    Skills: online-checks.md (Call lines = answers of 0; which failures are which; debug-next),
    proton-freebsd-debug triage row and eac-status.md update.
    65 review (100x, judge = Claude subagent, same vendor): 10 findings, 9 fixed (InitFilterText back to
    0 per Valve's docs with FilterText as the passthrough; DLC depots only for Valve-confirmed DLC;
    AllowP2PPacketRelay = 1; BConnected own label; own input copy in FilterText; `calls` output says
    the log's age and a next step), 1 rejected (debug-next on Hearth's Play: the owner asked for it).
    6 properties in verify/ledger.tsv hold, each failed on a hand-seeded defect (verify mutate cannot
    copy launcher/, which the port repo ignores). Installed 10:50 (hearth + library together: an older
    library rejects the session's new `depots=` key).

111. **2026-12-27: 66, a Linux reference for EAC on this machine (tools/linux-proton-ref/run.sh).**
    Valve's Proton 11.0-3 (proton-11.0-3), the EAC runtime and SteamLinuxRuntime_sniper are installed.
    linux-steam-utils' `lsu-run-in-chroot <runtime> <cmd>` runs Linux programs in that runtime under
    the Linuxulator; it needs Steam's lsu-launcher-service (Steam running) and mounts library folders
    from STEAM_COMPAT_LIBRARY_PATHS. Smoke test inside sniper: Linux 5.15.0, python3.9, NVIDIA Linux
    libs 580.196.07 with nvidia_icd.json, /mnt/tank visible with the variable. run.sh starts
    start_protected_game.exe with Valve's `proton waitforexitandrun` and Steam's compat variables in a
    separate prefix (~/src/linux-proton-ref/compatdata/<appid>), PROTON_LOG=1 into
    ~/src/linux-proton-ref. At the menu: `sudo python3 tools/eac-probe/eac_probe.py` (linprocfs).
    Expected unknowns: Vulkan/DXVK under the Linuxulator, EAC's ptrace/memfd path there (procvm_linux.ko
    is loaded), Valve's steamclient.so through lsteamclient. Status: written, syntax-checked; needs the
    owner to start Steam and run it.

112. **2026-12-27: Hearth runs Steam's install scripts (installed 11:34).**
    Steam runs each game's install script before the first launch and after updates: it writes
    legacycompat/evaluatorscript_<appid>.vdf and runs `proton run legacycompat/iscriptevaluator.exe
    'legacycompat\evaluatorscript_<appid>.vdf'` (steam.log on this machine). Games Hearth installs
    and starts itself never had them run (Steam-run ones did: HD2 `EAC_Installed`, NIGHTREIGN
    `easyanticheat2 install`). Which files: the depot manifest flag InstallScript = 0x100 (live
    manifests: HD2 tools/installscript.vdf, NIGHTREIGN Game/easyanticheat/install_script.vdf, Marvel
    Rivals none); not in app info (no `installscript` key anywhere, checked). Evaluator file, from
    Valve's iscriptevaluator.exe strings and tests on a scratch prefix: `"evaluatorscript" { "0" {
    appid, mode, uninstall, language, install_path, compat_installscript {..} } }`; `install_path`
    is the Linux path (the evaluator translates it: S:\steamapps\common\...), not
    steamtinkerlaunch's older `linux_install_path`; only `mode 1` runs "Run Process" (EAC setup ran,
    EasyAntiCheat_EOS installed, step mark written); 0/2/3 do not. Hearth: installer records the
    flagged files (<data>/install-scripts/<appid>.list); before a Hearth launch (not the Steam
    bridge) install_scripts::run_pending builds the file (InstallScript block copied as written),
    links Steam's legacycompat files beside it, runs the evaluator with the game's own Proton command
    and prefix (10 min limit, log ~/.local/state/hearth/logs/installscripts-<appid>.log), marks the
    build done; never blocks the launch. Fallback for older installs: files named installscript.vdf /
    install_script.vdf. Tests: hearth 126 (block extraction, evaluator file, find).

113. **2026-12-27 11:36-11:42: first 66 reference runs failed; the second one killed Steam and the KDE shell.**
    11:37 run (sniper): Proton 11.0-3 started, then `wineserver: ... GLIBC_2.38 not found`: Proton 11's
    toolmanifest says `require_tool_appid 4183110` = SteamLinuxRuntime_4 (steamrt4 4.0.20261110, glibc
    2.41, in /mnt/tank/SteamLibrary), not sniper (2.31). 11:42 run: sniper chroot half set up (`tmpfs:
    Device busy`, no lib/x86_64-linux-gnu), then run.sh's exit called `lsu-umount`, which unmounts EVERY
    mount of the user under ~/.steam/tmp, including the runtime the running Steam client lives in:
    Steam's processes died 11:42:05 (MemoryInfra/CacheThread SIGTRAP, COfflineMessage SIGSEGV) and
    plasmashell then hung (main thread in uwait, no /PlasmaShell on D-Bus); restarted with kstart.
    Fixes: run.sh uses SteamLinuxRuntime_4 and unmounts only its own chroot (~/.steam/tmp/
    SteamLinuxRuntime_4/*), never lsu-umount. Smoke test without Steam stops (as designed) at the
    lsu-launcher-service mount; test mounts removed. KDE: task-manager tooltips (window thumbnails)
    turned off, so plasmashell no longer loads the Qt 6.12 kpipewire plugin (479 loads in the session
    log; config backup ~/src/plasma-appletsrc.backup-*). Real fix still open: a plasma6-kpipewire built
    for qt6 6.11.3 (or qt6 6.12 everywhere). Status: run.sh written + syntax-checked; needs Steam up.
    Next (66, owner): start Steam, `tools/linux-proton-ref/run.sh 2622380`, probe at the main menu.
    HD2/Marvel Rivals: no run since Hearth 65 (10:50); the "launch from Steam" / SteamInput::Init
    logs are all from before it.

114. **2026-12-27 11:54-12:05: 66 on SteamLinuxRuntime_4 gets past glibc; Valve's Wine cannot start wineserver: the Linuxulator ignores MAP_FIXED_NOREPLACE.**
    run.sh with runtime 4: mounts fine, Proton 11.0-3 builds the prefix ("Upgrading prefix from None to
    11.0-100"; the amdxcffx64.dll copy error is harmless, the AMD file is absent), then nothing. By hand
    in the chroot: `wine --version` = wine-11.0, `wineserver --version` OK, `wine cmd /c ver` -> "wine:
    could not exec wineserver". ktrace (scratchpad wine66.ktr): Valve's 64-bit wine loads x86_64
    ntdll.so, which re-execs the i386 wine-preloader (upstream reexec_loader: "default to 32-bit loader
    to support 32-bit prefixes", same on Linux). In that 32-bit process Wine's reserve_area() asks
    mmap(0x82000000, ..., MAP_FIXED_NOREPLACE|MAP_NORESERVE) and gets 0x9d83d000 back (a hint, not a
    clash), then keeps it with MAP_FIXED; the halving loop fills everything above the heap
    (0xdc82d000, 0xec42d000, ... 0xfbfad000). Later mmap(0, 0x9000) (posix_spawn stack) and
    mmap(0, 0xc3000) fail ENOMEM, so wineserver is never spawned. Cause: sys/compat/linux/linux_mmap.c
    has no LINUX_MAP_FIXED_NOREPLACE (0x100000); the flag is dropped and the address used as a hint
    (with its "try MAP_FIXED|MAP_EXCL, else anywhere" fallback). Not the 32 GB kern.maxdsiz:
    compat.linux32.maxdsiz clamps the 32-bit data limit to 512 MB (brk 0x7d405000 + 512 MB = 0x9d405000,
    where the mappings start).
    Fix: kmod/kernel-patches/patch-linux-mmap-fixed-noreplace.diff: NOREPLACE -> MAP_FIXED|MAP_EXCL; on failure,
    if the range overlaps a mapping (linux_mmap_range_busy, read lock), EEXIST as on Linux. Only
    linux_common.ko changes (amd64): built from ~/src/sys-noreplace with -Werror; install steps in
    kmod/kernel-patches/README.md (owner, sudo, reboot). Test kmod/kernel-patches/tests/map_fixed_noreplace_test.py in the
    runtime 4 chroot: stock = 1 PASS, 2 FAIL (busy range mapped at 0x801362000). Steam's chroot was
    never touched (21 mounts before and after; only SteamLinuxRuntime_4 unmounted).
    Also a platform gap for any 32-bit Linux program using the flag (glibc's own users, Wine): roadmap row.
    Next: owner installs the module + reboot, then run.sh 2622380 again.

115. **2026-12-27 18:40-18:50: 66 without a reboot: three more Linuxulator gaps under Valve's Wine, all with workarounds in run.sh.**
    Patched linux_common.ko is installed but not loaded (no reboot yet; uptime 1 d 22 h).
    a) NOREPLACE stand-in: tools/linux-proton-ref/noreplace-preload.c (LD_PRELOAD via glibc $LIB,
       x86_64 + i386, built by run.sh with clang, freestanding). Wraps mmap/mmap64: NOREPLACE result
       at another address -> munmap + EEXIST. map_fixed_noreplace_test.py on the stock kernel:
       without 1 PASS 2 FAIL, with the preload 1 PASS 2 PASS. ktrace: Wine's misplaced reservations
       are now unmapped (munmap(0x9d83d000, 0x3eff0000) after each).
    b) Still "could not exec wineserver": mmap(0, 0x9000) ENOMEM x4. FreeBSD's mmap(0) floor is
       brk + lim_max(RLIMIT_DATA) = 0x9d405000 (vm_mmap_object -> vm_map_find_min) and Wine reserved
       all above it; Linux would use the free space below. `ulimit -d 16384` moves the floor under
       Wine's 0x7f000000 reservation: wineserver starts.
    c) Then "wineserver: out of memory": ktrace shows /dev/ntsync opened and
       ioctl(0x40084e87 = Linux NTSYNC_IOC_CREATE_EVENT) -> EINVAL; messages: "linux_ioctl_fallback
       fd=10, cmd=0x40084e87 ('N',135) is not implemented". PROTON_NO_NTSYNC=1 -> "using server-side
       synchronization".
    d) Then wineboot c00000e5: wine64-preloader (i386-unix/, a 64-bit static-PIE) SIGBUS right after
       mmap(0x110000, 0x67ef0000, MAP_FIXED). It set FS to 0x10260a0, i.e. it runs at
       kern.elf64.pie_base 0x01021000: amd64/linux/linux_sysvec.c sv_flags has no SV_ASLR, so
       imgact_elf always uses pie_base for Linux PIEs (Linux: 0x555555554000). The preloader maps its
       reservation over its own code. Fix without reboot (owner, root):
       sysctl kern.elf64.pie_base=0x555555554000 (not persistent; undo 16912384). run.sh refuses to
       start until it is set.
    Status: a-c tested in the chroot (`wine cmd /c ver`); d needs the sysctl, then the smoke test and
    run.sh 2622380. Roadmap rows added for b, c, d.

116. **2026-12-27 18:58-19:05: 66 runs! Valve's Proton 11 boots the prefix and starts NIGHTREIGN's EAC bootstrapper; EAC 206 at "Wine module mapping": Linux /proc/self/fd reopen of a memfd.**
    Owner set kern.elf64.pie_base=0x555555554000. wineboot/services/winedevice run under Valve's Wine;
    start_protected_game.exe loads (182137.720). anticheatlauncher.log: "System name: 'linux64'", module
    download 200 (13.35.78.22), "Starting Wine module mapping, Wine version: 11.0", 23 ms later "Failed to
    map the anti-cheat module", 206 'Failed to load the anti-cheat module.' (owner saw the same dialog).
    Cause (reproduced in 4 lines of python in the chroot): linprocfs /proc/<pid>/fd is a symlink to /dev/fd
    (fdescfs), and fdescfs open() dup()s the descriptor, so the new fd shares the memfd's offset (at the
    end after the write). Linux opens a NEW file description at offset 0. glibc dlopen("/proc/self/fd/N")
    -> "file too short". EAC's loader writes the module into a memfd then dlopens that path (our native
    port hides this in the eac-glibc stand-in's fdlopen, step 6 of eac-wine-loader.md).
    Fix: kmod/kernel-patches/patch-fdescfs-linux-memfd-reopen.diff (fdescfs.ko only): for a Linux process
    and a DTYPE_SHM descriptor, fdesc_open builds a new struct file (falloc_noinstall + shm_hold + finit
    with shm_ops, offset 0), installs it at a temp fd and returns ENXIO, so dupfdopen() moves it into place.
    Builds with -Werror. Test kmod/kernel-patches/tests/memfd_proc_fd_reopen_test.py on stock: 1, 2, 3 FAIL
    (3 = "file too short", the EAC error). Swappable without reboot once Steam is closed (README).
    Known limit: if dupfdopen() fails after the temp fd is installed (fd table full), the temp fd stays open.
    Next: owner swaps fdescfs.ko, test PASS, run.sh 2622380 again.

117. **2026-12-27 19:10-19:25: fdescfs fix works (test 1-3 PASS, swapped without reboot); EAC still 206: Linuxulator pread() fails on every memfd.**
    Owner swapped fdescfs.ko (kldstat id 59, hash = build). memfd_proc_fd_reopen_test: all PASS. run.sh:
    same 206 at 00:15:12 and 00:16:06. ktrace (-H, loader thread 136742 of start_protected_game 51785):
    memfd_create(0x2) = 30, write(30, 12 MB) ok, open /proc/51785/maps + read all, then
    openat("/proc/self/fd/30") = 32, read(32, 0x340) = 832 (fdescfs fix: was 0), then
    pread(32, 0x268, off 0xba34c0) = EINVAL, close, 206. Reproduced in python: pread on ANY memfd -> EINVAL
    (original fd too). Cause: sys/compat/linux/linux_file.c linux_pread() calls fgetvp() after a successful
    kern_pread() (to return EISDIR for directories); a memfd has no vnode, fgetvp -> EINVAL, returned as the
    pread result. glibc's dlopen preads the program headers when they lie past its first 832-byte read (EAC's
    module keeps them at the end of the file; libm's fit, which is why the libm dlopen test passed).
    Fix: kmod/kernel-patches/patch-linux-pread-memfd.diff: fgetvp EINVAL after a successful read -> return 0.
    linux64.ko built (-Werror; vDSO needs ~/src/sys-noreplace/include -> /usr/include). Test check 3 added
    (pread on a memfd). Swappable without reboot with Steam closed (README). linux.ko (32-bit) not rebuilt.
    Also: run.sh now waits up to 60 s for Proton's processes before unmounting (had left 4 mounts).

118. **2026-12-27 19:35-20:10: linux64 pread fix loaded (no reboot), test 1-4 PASS; EAC maps and runs its module, talks to EAC's servers, then 208 "Launch Error: 256".**
    EAC module now: memfd, maps, dlopen via /proc/self/fd (pread 616 ok), then /proc/<pid>/status,
    getppid()=1 -> open /proc/1/comm ENOENT, /tmp/eac.flag, os-release, stat /sys/class/dmi/id/sys_vendor and
    product_name ENOENT, container markers, DNS, TLS to EAC (ClientHello .. 943-byte request).
    Run A (ktrace): recvfrom -> EINTR, from wineserver SIGUSR1 (393 tgkill to that thread; with a socket
    SO_RCVTIMEO Linux also returns EINTR). Run B (ktrace + WINEDEBUG=+server, unix_tid map): the loader is
    Wine thread 015c, the same thread that downloaded the module with Windows sockets (3609 APC_ASYNC_IO);
    702 SIGUSR1, none after memfd_create; the module got a 687-byte reply, sent a 31-byte TLS close and the
    launcher said 256. So the signals are a side race, not the cause: EAC's server answers and refuses.
    Difference from our native port (which reaches 301): it fakes /proc/<ppid>/comm and /sys/class/dmi/id
    (patch-dlls_ntdll_unix_signal_x86_64.c dmi_files[]); linprocfs has no comm, linsysfs no dmi.
    Fix: kmod/kernel-patches/patch-linux-proc-comm-sys-dmi.diff: linprocfs /proc/<pid>/comm (p_comm, 15
    chars + newline, = status Name:, set by PR_SET_NAME); linsysfs /sys/class/dmi/id/* from smbios.* kenv,
    same table as the native port, serials/uuid 0400. Both modules build (-Werror). Test
    tests/linux_comm_dmi_test.py: stock 1-5 FAIL. Swappable without reboot, Steam closed (README).
    run.sh: LINUX_REF_LOG=+server (etc.) adds Wine channels.

119. **2026-12-27 20:15-20:30: comm/DMI modules loaded (no reboot), test 1-5 PASS; EAC now runs its anti-debug ptrace check, then 210 "Unexpected error (#1)": Linuxulator PTRACE_CONT keeps syscall stops.**
    Module now also reads /proc/1/comm ("init"), /proc/1/cmdline, /proc/1/status, /proc/mounts, tries
    /sys/devices/virtual/dmi/id/{board,product}_name (ENOENT: Linux's real path, not created) and
    /proc/bus/pci/devices (EISDIR on read: a directory in linprocfs, a file on Linux), then
    clone(SIGCHLD) child 77734: prctl(PR_SET_DUMPABLE) EBUSY?, PTRACE_TRACEME, SIGSTOP, memfd_create,
    write 6.7 MB (embedded helper). Parent: SETOPTIONS(0x11 TRACESYSGOOD|TRACEEXEC), PTRACE_SYSCALL and
    GETREGSET steps, PTRACE_CONT, blocking wait4 returned before the child's exec, kill(SIGKILL) x2, then
    the report to EAC and 210. Cause: kern/sys_process.c PT_SYSCALL sets p_ptevents |= PTRACE_SYSCALL and
    PT_CONTINUE never clears it; compat/linux/linux_ptrace.c maps PTRACE_CONT straight to PT_CONTINUE. Linux
    decides per resume. tests/ptrace_cont_test.py reproduces: after PTRACE_CONT another syscall stop (0x85)
    instead of the exec event.
    Fix: kmod/kernel-patches/patch-linux-ptrace-cont.diff: PTRACE_CONT/SINGLESTEP first clear PTRACE_SYSCALL
    from the event mask (PT_GET/SET_EVENT_MASK), keeping exec/fork/LWP events. Built into linux64.ko with the
    pread fix (-Werror). Owner to swap linux64.ko again.
    Also added (linsysfs.ko rebuilt): /sys/devices/virtual/dmi/id/* (same files; test check 6).
    Still open, seen in the same run: /proc/bus/pci/devices as a file.
    KDE again (20:50): after Steam menu -> Exit, plasmashell froze (D-Bus only / and /FileUndoManager, main
    thread idle in poll). Steam's launcher (ruby /opt/steam-utils/bin/steam, pid 74376) was a ZOMBIE whose
    parent was plasmashell: Steam (started from Claude's shell, inside a Konsole under plasmashell) was
    reparented to plasmashell, which acts as a reaper, and plasmashell never reaped it. Same trigger as
    11:42 (Steam dying). Restarted with `plasmashell --no-respawn` (kstart from a short-lived shell did not
    stay up). Open: why plasmashell stops after Steam exits (kpipewire Qt 6.12 vs 6.11 build is the main
    suspect; stacks saved in Claude's scratchpad plasma-hang-stacks.txt). Workaround: owner starts Steam
    from the menu; Claude does not start Steam from its shell.

120. **2026-12-27 20:50-21:05: linux64 (PTRACE_CONT) + linsysfs (devices/virtual dmi) loaded, all 12 test checks PASS; EAC still 210: PTRACE_GETSIGINFO at the exec stop returns EINVAL.**
    ktrace: child 94346 now writes the helper, F_ADD_SEALS, opens the game exe, reads /proc/self/exe and
    execve()s (Proton's launcher path); parent gets the exec stop, then ptrace(0x4202 GETSIGINFO) = EINVAL,
    kill(SIGKILL) x2, report, 210. Cause: linux_ptrace_getsiginfo() needs PL_FLAG_SI; FreeBSD keeps no
    siginfo for exec/syscall stops. Linux builds one (ptrace_do_notify: SIGTRAP, si_code = the wait()
    status code, si_pid/uid of the tracee). Fix (same patch-linux-ptrace-cont.diff): synthesize it for
    PL_FLAG_EXEC (code 0x405) and PL_FLAG_SCE/SCX (0x85 with TRACESYSGOOD, else 5); other stops stay EINVAL.
    tests/ptrace_cont_test.py checks 3-4 added: current module 3, 4 FAIL (EINVAL). linux64.ko rebuilt
    21:02 (-Werror). Owner to swap linux64.ko again.
    KDE root cause found (21:10): plasmashell quit (exit 0) when Steam exited. linux-steam-utils'
    /opt/steam-utils/bin/steam:302 runs Process.kill(:TERM, 0) after Steam exits = SIGTERM to its whole
    process group, which was plasmashell's (steam-launch exec'd Steam from the KDE menu). Same at 11:42
    and 20:50. Fix: ~/.local/bin/steam-launch now runs Steam under /usr/sbin/daemon -o (setsid, own
    process group; verified pgid differs). Backup: steam-launch.before-setsid. Still exposed: game
    .desktop shortcuts with Exec=steam steam://rungameid/... call /usr/local/bin/steam directly (same
    kill on exit). Upstream: linux-steam-utils should not kill(0) a group it did not create.

121. **2026-12-27 21:10-21:20: GETSIGINFO fix loaded (ptrace test 1-4 PASS; Steam now in its own process group 4133 vs plasmashell 1674); EAC still 210: PTRACE_SETREGSET missing.**
    ktrace: GETSIGINFO at the exec stop = 0; parent readlinks /proc/<child>/exe, steps ~52 syscalls of the
    exec'd helper, reads /proc/<child>/maps, PEEKTEXTs 8 words at the image base, POKETEXT int3 (0xcc) at
    the entry 0x5555565591f0, PTRACE_CONT, wait (child hits the int3), then ptrace(0x4205 SETREGSET,
    NT_PRSTATUS) = EINVAL, restores the byte, kill x2, report, 210. The Linuxulator only had GETREGSET.
    Fix (same patch-linux-ptrace-cont.diff): linux_ptrace_setregset_prstatus: read regs, overlay the
    caller's iovec bytes (Linux allows short), linux_to_bsd_regset, PT_SETREGS, iov_len = bytes used.
    tests/ptrace_cont_test.py check 5 (SETREGSET r15, reread): current module FAIL EINVAL. linux64.ko
    rebuilt 21:17 (-Werror). Owner to swap linux64.ko again.

122. **2026-12-27 21:40-21:56: SETREGSET loaded (ptrace test 1-5 PASS); EAC goes on: restores the int3 byte, rereads maps, PEEKs ~154 words of the helper, POKEs "/proc/self/fd/3" onto its stack, then GETREGSET NT_PRFPREG = EINVAL ("not implemented") -> kill, 210.**
    (First the owner's swap had not reloaded linux64: kldstat id 68 unchanged; redone with Steam fully
    exited.) Also: run.sh stop with SIGTERM left start_protected_game, Wine steam.exe, svchost and xalia
    running (they ignore TERM) and a second run started on top of them; run.sh now kill -9s every process
    fstat sees under its chroot before unmounting; Claude stops the bootstrapper with SIGKILL.
    Fix (same patch-linux-ptrace-cont.diff, amd64 only): GETREGSET/SETREGSET NT_PRFPREG and PTRACE_GETFPREGS/
    SETFPREGS (FreeBSD struct fpreg == Linux user_fpregs_struct, 512-byte FXSAVE, CTASSERT). Ahead of the
    likely next step (EAC set up "/proc/self/fd/3" to make the helper exec its memfd): SETREGS/SETREGSET now
    keep the tracer's rax except at a syscall-entry stop (linux_to_bsd_regset always put orig_rax into rax).
    Test check 6 (NT_PRFPREG get 512 bytes, mxcsr 0x1f80, set back): current module FAIL EINVAL. linux64.ko
    rebuilt 21:56 (-Werror). Owner to swap linux64.ko again.

123. **2026-12-27 22:00-22:25: VERSION 66 RESULT. Valve's Linux Proton 11 on FreeBSD: EAC 301 and NIGHTREIGN opens, but the ONLINE CHECK FAILS, same as our native Proton.**
    linux64 21:56 loaded (ptrace test 1-6 PASS). 301 'Easy Anti-Cheat successfully loaded in-game' at 03:04
    (all processes under ktrace) and 03:14/03:21 (ktrace on the bootstrapper only); without any tracing 210
    every time (3 runs, with and without dummy-uvm): a timing race in the anti-debug check (it polls
    wait4(WNOHANG) + 100 us nanosleep after each injected step). Success trace kept:
    scratchpad eac66i.ktr (all processes), eac-boot.ktr.
    Game first crashed after 301 with vkd3d "Failed to create Vulkan device, vr -3": the game never loaded
    dummy-uvm.so (Wine rebuilds the env of processes started from Windows code, LD_PRELOAD lost) and
    /dev/nvidia-uvm open = ENOENT. Fix in run.sh: write /usr/steam-utils/lib64/dummy-uvm.so into the
    chroot's /etc/ld.so.preload (tmpfs, fresh per mount). Note: steam-launch's LSU_EXTRA_PRELOAD is read by
    nothing in linux-steam-utils.
    Then the game ran (intro, loading, SLSession thread, EOSSDK-Win64-Shipping.dll loaded); owner: "game
    opened, but failed online check as normal". At 194377.443 Wine: "segv_handler Got unexpected trap 3"
    (an int3 arrived through SIGSEGV instead of SIGTRAP) -> signal 11.
    CONCLUSION: the online failure is a FreeBSD platform difference seen by the in-game EAC client / EOS,
    not our Wine/Proton. Version 67 is no longer "copy Linux Proton": it is finding that platform
    difference (both stacks show it). Also open: the 210 timing race; int3 delivered as SIGSEGV.
    Kernel work today, all loadable without reboot (kmod/kernel-patches): fdescfs memfd reopen; linux64
    pread on memfd + ptrace CONT/GETSIGINFO/SETREGSET/FP regs/rax; linprocfs comm; linsysfs dmi.

124. **2026-12-27 22:30-23:00: version 67 step 1. What the in-game EAC module sees: live maps of NIGHTREIGN under Linux Proton.**
    Valve's Wine EAC code (loader.c EAC runtime path, loadorder.c bridge order, kernelbase "Easy
    Anti-Cheat Bootstrapper (EOS)" handling) is all present in our CachyOS Wine too; only seccomp
    (install_bpf, done by winesud for us) differs. The EAC bridge DLL is not loaded by the game (EOS EAC
    does not use it); EOSSDK-Win64-Shipping.dll is. /compat/linux/proc/<game>/maps (1913 lines): every
    line has device 00:00; EAC's in-game module (executable shm mappings, e.g. 0x555556820000 r-xp off
    0x20000) has NO name (Linux: "/memfd:<name> (deleted)"). linprocfs prints no name for shm objects at
    all, and the kernel drops memfd names. tests/linux_maps_dev_test.py: stock FAIL (maps 0:0, stat
    fff:6ff38). patch-linprocfs-maps-dev.diff (PLAN 88) applied to the linprocfs.ko build (with comm):
    builds; owner to load. Next: memfd names without reboot (linux64 interns the name into shm_path;
    linprocfs prints it). Plans for 67-70, the Elden Ring patch, gaps and packages:
    proton76fixes-byound.md (the "where we are" file).

125. **2026-12-27 22:44-22:55: maps device fix loaded (test PASS; game maps now b72:bde06 for kernelbase), EAC 301 with the bootstrapper slowed; the game still dies ~1 min in: "Got unexpected trap 3" = a Linuxulator bug.**
    amd64/linux/linux_sysvec.c linux_rt_sendsig: sc_trapno = bsd_to_linux_trapcode(code) with code =
    ksi_code (the si_code), not ksi_trapno. Plain faults come out as 14 by luck (FreeBSD's si_code for a
    Linux process's page fault is T_PAGEFLT=12 -> 14), but SIGBUS/BUS_OBJERR=3 (fault the object cannot
    serve, e.g. past end of a mapped file; translated to SIGSEGV by linux_translate_traps) -> trap 3 ->
    Wine's segv_handler default case -> game killed. Same mistake twice in linux32_sysvec.c; i386's old
    sendsig uses ksi_trapno. tests/linux_sigsegv_trapno_test.py: 4 = past end of file -> "signal 11 trap
    3" on the current module (Linux: SIGBUS trap 14; Wine treats 14 the same for SIGSEGV/SIGBUS).
    Fix: patch-linux-sendsig-trapno.diff (ksi_trapno; `code __unused`). linux64.ko + linux.ko build.
    Owner did not yet get an online verdict: the game crashed before/at the online attempt.

126. **2026-12-28 02:00-02:20: trap fix loaded (linux64 id 73), test 4/4 PASS; new fix: SIGKILL of a ptrace-stopped tracee.**
   The ptrace test passed all 6 checks, then hung at its cleanup
   (`kill(child, SIGKILL); waitpid(child)`): the child sat in `_ptracestop`
   with SIGKILL pending (`procstat -i`: KILL `P`). FreeBSD's tdsendsignal()
   ignores SIGKILL to a traced, stopped process ("no further action") until
   the debugger resumes it; Linux kills it at once. EAC's anti-debug check
   ends its traced helper this way, so a stuck helper can stall the
   bootstrapper (a candidate for the 210 race too).
   Fix (`kmod/kernel-patches/patch-linux-kill-stopped-tracee.diff`,
   `linux_signal.c`, linux64.ko and linux.ko built 02:16): when a Linux
   tracer sends SIGKILL to its own tracee in a trace stop (kill, tkill,
   tgkill), do PT_KILL instead. Test: `ptrace_cont_test.py` check 7 (FAIL
   on id 73: "still stopped after 5 s"; bounded by an alarm now).
   Owner goal (2026-12-28): long term, port things to run natively; now,
   custom kernel work so every EAC game passes the online checks.

127. **2026-12-28 10:10-10:20: the EAC 210 "#1" was never a timing race: prctl(PR_SET_DUMPABLE, 0) blocks the tracer.**
   SIGKILL fix loaded (linux64 id 74, ptrace test 7/7). NIGHTREIGN at full
   speed: still 210. A run with ktrace on the bootstrapper only (no -i)
   still failed and showed the failing call: parent `linux_clone` ->
   `linux_wait4(child)` -> `linux_ptrace(0x4200 SETOPTIONS, child, 0, 0x11)`
   = EPERM -> `kill(child, SIGKILL)`. A run with -i passed (301) and showed
   the helper: `linux_prctl(0x4 PR_SET_DUMPABLE, 0)` = **EBUSY**, then
   TRACEME, then `tgkill(self, SIGSTOP)`. The Linuxulator maps dumpable 0
   to procctl PROC_TRACE_CTL disable (P2_NOTRACE); p_candebug()
   (kern_prot.c:2379) then refuses even the TRACEME tracer. trace_ctl()
   returns EBUSY while the process is ktraced, so ktrace "fixed" it.
   Fix (`linux_ptrace.c` TRACEME, in `patch-linux-ptrace-cont.diff`, linux64.ko
   10:18): a process asking to be traced lifts its own P2_NOTRACE first, as
   Linux never blocks a TRACEME tracer. Test: `ptrace_cont_test.py` check 8
   (child does prctl(PR_SET_DUMPABLE, 0) first; FAIL on id 74: errno 1).
   Owner tried online with trap + SIGKILL fixes (the -i run, 301): **still
   fails**, the game stays up now.
   10:32: fix loaded (linux64 id 75), all kernel tests PASS (ptrace 8/8),
   NIGHTREIGN under Linux Proton with **no ktrace**: EAC 301. "#1" fixed.

128. **2026-12-28 10:34-10:53: the game's ~70 s death, traced; online still fails (owner).**
   Game-process ktrace during the online try (`eac-debug/scripts/eac-run.sh`,
   EAC_TRACE_GAME=1): a plain Linux thread (comm `wine64`, EAC's in-game
   module) polls `/proc/<pid>/status` every ~2.5 s; another reads
   `/proc/self/maps` (36 KB at that time) and mprotects its own heap. Not
   the cause: maps is complete in 4 KB reads (new test
   `linux_maps_size_test.py`, PASS on stock), no kill/tgkill/exit_group.
   Signal trace (`EAC_GAME_FAC=cs`, 10:52:58): main thread 285363
   `PSIG SIGBUS caught handler=0x555559fb6f20 code=BUS_OBJERR`, then
   `SIGSEGV caught` (same handler, mask 0x60482203, SEGV_MAPERR), then
   `SIGSEGV SIG_DFL` -> exited on signal 11 (no core: the game sets
   dumpable 0). One handler for both SIGBUS and SIGSEGV: not Wine's own
   (Wine has separate bus/segv handlers), most likely EAC's in-game module
   chaining to Wine. Next: `scripts/sigbus-catch.d` (dtrace, root) freezes
   the game at the SIGBUS to read the address, the mapping and the stack.
   11:04 dtrace caught it: `sig 10 code 3 addr 5555568aa5d5 trapno 9`,
   rip = addr: a **general protection fault** (T_PROTFLT). FreeBSD's trap()
   sends SIGBUS/BUS_OBJERR for #GP; linux_translate_traps() only relabels it
   SIGSEGV inside the frame, so the SIGBUS handler ran, SIGSEGV stayed
   unblocked, si_code 3 (Linux SEGV_BNDERR) and si_addr = rip. Linux: the
   SIGSEGV handler, SIGSEGV blocked, SI_KERNEL, si_addr 0. Fix in
   linux_rt_sendsig (`patch-linux-sendsig-trapno.diff`, linux64.ko 11:05).
   Test `linux_gpfault_signal_test.py`: stock 1/5 (handler SIGBUS, code 0x3,
   addr = rip, SEGV unblocked; trapno 13 PASS).

129. **2026-12-28 11:15-11:30: Linux Proton: #GP fix loaded (id 92), test 5/5; game now quits cleanly. Native Proton through Steam: game never opened (owner), fixed in the stand-in.**
   Linux Proton run 11:15: the #GP now reaches Wine's handler
   (`handle_syscall_fault code=c0000005 addr=0x5555568aa5d5`, rcx/r12 =
   0x7dabfd8b0bde5370, "Process is terminating, aborting"): the fault is in
   the game's exit path (save file NR0000.sl2 written at the same time), not
   EAC killing it. Open: a mangled pointer at exit under the Linuxulator.
   Owner's Steam launch (native 11.0.20261204_64, 11:20): EAC 301, then
   nightreign.exe crashed on purpose (write to 0xBEEF in steam_api64) after
   `Exception 0xc0000005 at .../eac-glibc/libc.so.6 + 0x5349` ->
   "Access violation in steamclient_init"; start_protected_game crashed
   next. Cause: eac-libc.c `in_rtld_locked()` scanned the stack up to the
   pthread stack's end, but ran on Wine's 1 MB syscall stack at 0x100000000
   and read past it (0x100100000). Fix: use the pthread bound only when sp
   is inside it, stop at the first unmapped page (mincore). Built from
   ~/src/port49 (WRKDIRPREFIX ~/src/work-49): package-tests 17/17 PASS,
   ~/src/packages/proton-builds/proton-cachyos-11.0.20261204_64.pkg 11:29.

130. **2026-12-28 11:35-12:00: native Proton layer, items 1-5 (owner order). Owner: game opens again on _64 (installed 11:34:48), online still fails.**
   1 (#GP as Linux SIGSEGV/SI_KERNEL) and 2 (prctl DUMPABLE): not needed
   natively. The native game shows no fault during play (only at exit:
   ntdll.so NtDuplicateObject+0xbda, null+8, during mmdevapi PROCESS_DETACH,
   a Wine exit bug), and the native launcher makes no prctl (raw syscalls:
   wait4 6630, nanosleep 6622, open, read, ptrace 4, memfd_create 3; EAC 301).
   3 (maps devices + /memfd names): already in eac-libc.c proc_maps_fd
   (PLAN 88/100), package test eac_proc_maps.
   4 (/proc/<pid>/status): EAC's in-game watchdog reads it every ~2.5 s and
   got 202 bytes (14 fields); Linux has ~55. eac-libc.c proc_fake_text now
   writes the full Linux 6.x layout (NStgid.., Vm*, Sig* mapped to Linux
   numbers by linux_sigmask, CapBnd, NoNewPrivs, Seccomp 2 +
   Seccomp_filters 1 as in a Linux Proton process, Cpus_allowed, ctxt
   switches). Syntax-checked; package NOT rebuilt yet (owner stopped the
   build to move on).
   5 (SIGKILL of a stopped tracee): already in eac-netfix.c:927 (PT_KILL).

131. **2026-12-28 12:10-12:20: item 4 built; Valve Linux Proton vs ours compared: no EAC difference in Wine or the launcher.**
   Package _64 12:10 with the Linux-complete status (package-tests 17/17).
   Wine (valve-wine proton_11.0 957ac7c vs cachyos 20261204): the same five
   files carry EAC code (kernelbase/process.c bootstrapper, ntdll
   signal_x86_64.c, unix/loader.c PROTON_EAC_RUNTIME, unix/loadorder.c,
   ws2_32/protocol.c) and the EAC hunks are identical (loadorder.c differs
   only by amd_ags_x64). proton scripts: neither handles EAC itself; both
   runs get PROTON_EAC_RUNTIME / PROTON_BATTLEYE_RUNTIME from Steam. Neither
   Wine exports GetProcAddressForCaller / LdrGetProcedureAddressForCaller
   (our eos watcher's targets were guesses), so "not found" there is not a
   gap. Native +eos (11:44 run): EOS GetProcAddress((no module), "") NOT
   FOUND at 242404.798, "Anti-cheat client not available" at 242419.966
   after the 15 s hold, then EOSAuth TokenGrant and ConnectClientAuth
   succeed. The in-game module still never answers EOS, in both stacks.

132. **2026-12-28 12:30-13:00: Proton 68 step 1 (trace EAC's hooks) + kernel memfd names.**
   Native: eac-libc.c logs, with EAC_LIBC_TRACE=1 in the game's
   environment, every file mapping through the glibc mmap EAC hooks
   ("eac-trace mmap(..., fd N <path>, ...)") and every mprotect with its
   caller ("eac-trace mprotect(...) caller"): does EAC ever unlock a Windows
   DLL page? Package _64 rebuilt with it.
   Kernel: probe under the Linuxulator: memfd readlink "anon_inode:[unknown]"
   (Linux "/memfd:<name> (deleted)"), maps "00:00 0" no name, fstat
   0:3b/148497. Fix in three loadable modules
   (`patch-linux-memfd-names-modules.diff`): linux64 memfd_create keeps the
   name as shm_path (interned, M_TEMP, cap 512); fdescfs readlink
   DTYPE_SHM "memfd:" -> "/memfd:<name> (deleted)"; linprocfs maps: shm
   objects held via shm_hold, name + shm_ino + fstat's st_dev (learned once
   with a probe shm in the reading thread). Test
   `linux_memfd_names_test.py`: loaded modules 0/3 (as expected).

## EAC on FreeBSD: where we are and what can still block us (2026-12-19)

How EAC works under Proton on Linux (no kernel driver: EAC's Linux path is
all user mode):
1. `start_protected_game.exe` (EAC bootstrapper, Windows code in Wine)
   downloads the `linux64` module and maps it into the Wine process
   ("Wine module mapping"). The module is Linux code: glibc calls plus raw
   Linux syscalls.
2. Anti-debug self-check: fork; child PTRACE_TRACEME + SIGSTOP; parent
   PTRACE_SYSCALL-steps it and reads registers; child memfd_create(),
   writes an embedded Linux program into it, seals it and execs it; the
   parent watches the exec event and keeps tracing the new program.
3. Then (expected, not seen yet): the helper runs, the module checks the
   game process, talks to EAC's servers, and the bootstrapper starts
   `eldenring.exe` / `helldivers2.exe`, which load the game-side module.

How FreeBSD stands in for Linux at each layer:
| Linux thing | FreeBSD stand-in | State |
|---|---|---|
| glibc for the module | libc6-shim + eac-libc + libeac-netfix.so | works to step 2 (PLAN 15-16, 39-41) |
| raw Linux syscalls in Wine | winesud.ko + ntdll linux_syscall_emulate | works (PLAN 8-11, 43) |
| same, in a forked child | winesud.ko fork hook | works (PLAN 45) |
| Linux ptrace/wait semantics | libeac-netfix.so translation | step 2 up to the exec (PLAN 41-46) |
| the exec'd Linux helper | FreeBSD's Linuxulator (as Steam) | first run with _13 |

What can still block us, most likely first:
1. **More ptrace mismatches** in step 2 (each is a small netfix fix, as
   PLAN 41-46): e.g. PTRACE_ATTACH/SEIZE, TRACEEXIT/EXITKILL, stops of the
   helper's threads. The eac-netfix log shows each.
2. **The helper under the Linuxulator**: `process_vm_readv/writev` are
   stubs there (linux_dummy.c: ENOSYS, and logged as "not implemented" in
   /var/log/messages); `seccomp` returns EINVAL. If the helper needs them:
   implement process_vm_readv/writev (gap item 1 in the roadmap; a small
   kernel change using proc_rwmem, or a module), and see what seccomp use
   it needs. Check `grep 'not implemented' /var/log/messages` after each run.
3. **The Linux helper tracing a FreeBSD process** (the Wine game): the
   Linuxulator's ptrace on a non-Linux tracee returns FreeBSD registers and
   numbers. If the helper traces the game, the translation must move into
   the kernel (Linuxulator ptrace) or the helper's view gets wrong numbers.
4. **Integrity checks of the module's own process**: /proc/self/maps and
   /proc/self/exe already emulated (PLAN 24, 38); a check that sees
   libc6-shim instead of glibc, or FreeBSD addresses, would end in an EAC
   error code other than 210 and needs a closer look.
5. **Game side** (after the bootstrapper succeeds): the game process loads
   the same module; same layers, probably few new gaps.
6. **Server side**: EAC trusts the "linux64" platform for these games
   (developer opt-in on Proton). Nothing here pretends to be anything else:
   we make FreeBSD behave as Linux does, we do not bypass checks. Hard stop:
   if EAC ever refuses a Linuxulator environment on purpose, it stays closed.
Helldivers 2 and ELDEN RING fail at the same step every time, so each fix
counts for both, and for other EAC/Proton games.

133. **2026-12-28 16:25-16:40: after the reboot, every kernel test PASSES, memfd names included; network ruled out as the main suspect.**
   Reboot activated linux_common.ko; installed linux64/linprocfs/fdescfs are
   the 12:24 memfd-names builds. eac-tests.sh: all PASS, linux_memfd_names_test
   3/3 (maps `00:3b 1660 /memfd:hearth-test (deleted)`). First run 16:36
   refused: the reboot reset kern.elf64.pie_base (owner: sysctl + sysctl.conf).
   Network: kernel is the custom ath10k-lkpi build, TCP RACK default, pf,
   wlan0 IPv6 disabled. Not the cause on the evidence: the bootstrapper
   talks to EAC's servers (301) and EOS authenticates (PLAN 131); the
   missing piece is EOS's local GetProcAddress lookup of the client.
   Candidates D1-D10 listed in proton76fixes-byound.md (new: uname 5.15.0
   vs 6.x, memfd maps device 00:3b vs Linux 00:01, seccomp state).

134. **2026-12-28 16:50-17:10: the network stack checked from the Linux side; the ath10k driver needs nothing for EAC.**
   Probe (Linux python3 in SteamLinuxRuntime_4, scratchpad net_probe.py):
   driver side complete: wlan0 MAC 98:22:ef:.. via SIOCGIFHWADDR, getifaddrs
   (AF_PACKET) and /sys/class/net/wlan0/address; IPv4 10.0.0.219; netlink
   RTM_GETLINK 3 links; TCP connect to api.epicgames.dev:443 OK.
   Linuxulator gaps (not the driver): /proc/net/{tcp,tcp6,udp,udp6,unix,
   if_inet6,arp,ipv6_route} ENOENT; /sys/class/net/*/{operstate,carrier}
   ENOENT; getsockopt TCP_INFO/TCP_CONGESTION/IP_MTU EINVAL; setsockopt
   IP_MTU_DISCOVER/IP_PKTINFO/SO_PRIORITY ENOPROTOOPT; abstract unix
   sockets; getifaddrs names loopback "lo" for links but "lo0" for addrs;
   no IPv6 (wlan0 IFDISABLED). No "not implemented" in dmesg.
   Game trace during the owner's online try (103413-game.ktr, 7.6 M lines):
   no open of /proc/net/* or /sys/class/net/*; socket failures are only
   nscd (absent), /tmp/nvidia-mps, X11 abstract socket (falls back),
   SO_PRIORITY and TCP_NODELAY on AF_UNIX sockets, one AF_INET6 connect
   (getaddrinfo's address sort). None is on the EOS/EAC path. Conclusion:
   neither the driver nor the Linux network layer is why EOS gets no
   anti-cheat client; the gaps above are "Linux completeness" items for 70.

135. **2026-12-28 19:40-20:20: the Linux network view completed (owner: "add the missing gaps"); Proton 65 with the native counterparts.**
   Kernel (`kmod/kernel-patches/patch-linux-net-view.diff`, test
   `tests/linux_net_view_test.py` 14 checks), built 19:52-19:55, not loaded yet:
   - linsysfs.ko: /sys/class/net/<if>/operstate (Linux rules: admin-down
     "down", link state up/down, no state "unknown") and carrier (1/0,
     EINVAL while admin-down, 1 on loopback).
   - linprocfs.ko: /proc/net/tcp, tcp6, udp, udp6, unix, if_inet6, arp in
     the Linux 6.x layout, from net.inet.{tcp,udp}.pcblist,
     net.local.{stream,dgram,seqpacket}.pcblist and the NET_RT_FLAGS dump
     (no socket locks here; reader sees what netstat would show it).
   - fdescfs.ko: readlink of a socket fd = "socket:[<inode>]"; the inode is
     the same in the tables (linux_sockino.h: socket KVA >> 4, 32 bits).
   - linux64.ko + linux.ko (linux_socket.c): IP_MTU_DISCOVER / IPV6_MTU_
     DISCOVER (DO/PROBE -> DONTFRAG, TCP accepts all, out of range EINVAL),
     IP_PKTINFO (set -> IP_RECVDSTADDR + IP_RECVIF, recvmsg merges them into
     one Linux in_pktinfo, sendmsg IP_PKTINFO -> IP_SENDSRCADDR), SO_PRIORITY
     (Linux's checks, no effect, get 0: FreeBSD's nearest, SO_VLAN_PCP, would
     tag frames), TCP_INFO (Linux 248-byte struct from FreeBSD's: state
     numbers, cwnd/ssthresh bytes -> segments).
   Native (Proton 11.0.20261204_65): eac-netfix.c TCP_INFO (same conversion),
   SO_PRIORITY range check, IP_MTU_DISCOVER fix (INTERFACE/OMIT had set DF;
   out-of-range was accepted). tests/eac_net.c check 7: installed _64 4/6
   FAIL, new library 6/6 PASS. The native stand-in already sends /proc/* to
   linprocfs, so EAC's module gets the new /proc/net files once loaded.
   Not done (asked, but configuration): IPv6 on wlan0 (IFDISABLED; owner runs
   the ifconfig/rc.conf lines). Native IP_PKTINFO stays ENOPROTOOPT: it
   needs recvmsg ancillary-data translation in libc6-shim.
   Patch note: patch-linux-memfd-names-modules.diff is whole-file (as its
   README row says), so patch-linux-net-view.diff applies after it.

136. **2026-12-29 03:00-03:15: NIGHTREIGN 206 "Failed to map the anti-cheat module" since 00:54 = the EAC stand-in was relinked with LLD, not a network or kernel problem.**
   anticheatlauncher.log: 301 at 20:19 (01:19Z), then 206 at 00:54, 02:09, 02:57
   ("Starting Wine module mapping" -> "Failed to map the anti-cheat module",
   a new message; not PLAN 116/117's dlopen 206). Bootstrapper syscalls
   (steam-2622380 log, 21514.386-21514.404): memfd_create 319 = 0x2b, write
   12 MB, getpid, open /proc/82097/maps, read ~74 KB, close, then nothing:
   it never mmaps or dlopens. It found no usable glibc in the maps.
   Cause: installed eac-glibc/libc.so.6 + libeac-netfix.so are 00:27 builds of
   the 00:11 eac-libc.c/.map (new socket wrappers: bind/listen/accept/accept4/
   shutdown/getsockname/getpeername/socketpair/sendto/recvfrom/sendmsg/recvmsg/
   select/freeaddrinfo/getnameinfo), linked by clang + LLD 19 (`.comment`),
   although the port has USE_GCC. LLD's layout: first PT_LOAD at offset 0 is
   R only, code in a second R E segment, RELRO. Every build that passed EAC
   (_64, the 20:02 _65) is GNU ld: first LOAD at 0 is R E. The installed
   "_65" pkg (pkg check -s clean) was repackaged with those libraries.
   Same source with gcc14 + the port's flags: R E at 0, package tests 14/14.
   New check in package-tests.sh: layout_<lib> (first LOAD at 0 executable);
   installed FAIL, GCC build and _64 PASS. Network: nothing new; the online
   failure is still PLAN 131's missing in-game answer to EOS.

137. **2026-12-29: glibc gaps between EAC's module and libc6-shim (owner: "work on the gaps"): uname said FreeBSD, signal/ioctl could abort, errno in FreeBSD numbers.**
   Runtime files complete (Proton EasyAntiCheat Runtime 1826330, 6 files = SizeOnDisk 274110).
   `eac-imports-check.sh`: 220 imports, 0 STUB, 0 MISSING, and no "is not implemented"/assert
   in the 20261204 logs; the module's dlsym only asks its own exports (a-d, x). But 141 imports
   go straight to the shim, and its source (2e3a804) shows these, now served by the stand-in:
   - uname: shim answers sysname "FreeBSD", release "15.1-RELEASE-p8"; the module's raw
     syscall 63 already answers Linux 6.12.0. Two answers in one process. Now one helper
     (lnx_uname) for both.
   - signal: `assert(sig != -1)` on every Linux signal with a different FreeBSD number
     (SIGBUS 7, SIGUSR1 10, SIGUSR2 12, SIGCHLD 17, CONT/STOP/TSTP, URG, IO, SYS, RT 34-64):
     abort (shown: shim's own signal(10) -> "Assertion failed ... shim_signal_impl");
     SIGSTKFLT 16 went on as FreeBSD SIGURG. Now a full map, handlers called with the Linux
     number (trampoline), a restored previous handler (Wine's, SA_SIGINFO) put back exactly,
     16/30/32/33 = EINVAL, SIGSYS never replaced (it carries the module's emulated syscalls).
   - ioctl: shim aborts on any request outside its list. Now its list goes to the shim,
     anything else -1 ENOTTY (as raw syscall 16), logged `eac-libc: module ioctl(...)`.
   - errno: the installed shim (pkg 20261019) has the 4-value table; our full-table patch
     (`upstream/libc6-shim-errno-sockopt.diff`) is only on the local branch. close, ftruncate,
     lseek64, epoll_create, epoll_ctl, opendir, fdopen, popen now go through SHIM_PASS
     (shim_errno_fix): opendir loop/long name = 40/36, was 62/63.
   Test `tests/eac_libc_gaps.c` (in package-tests.sh): installed stand-in FAIL (4 symbols
   missing), new build (gcc14, R E at 0) PASS 16 checks; package-tests 15/15 (installed 14/15).
   eac-imports-check.sh now flags signal/kill/raise/ioctl/uname as "check".
   Not covered: strerror(Linux errno) gives FreeBSD text (cosmetic); pthread_cond_timedwait
   is fine (shim translates ETIMEDOUT).
   Package _66 (16:51, ~/src/packages/proton-builds/proton-cachyos-11.0.20261204_66.pkg): stand-in
   GNU-ld layout (R E at 0), package-tests on the staged files 15/15. The 20261204 release
   tarball had never been extracted in ~/src/work-full (install-release.sh "not a Proton
   release"); extracted from distfiles (sha256 = distinfo).
   _66 started no game (Steam: exit code 1 at once): the hand-extracted release never got the
   port post-patch, so protonfixes checks.py opened /proc/sys/fs/file-max (FileNotFoundError,
   ~/.cache/proton-cachyos/last-launch.log). Patched the release dir, _67 (17:36): package-tests
   19/19 with new launcher_* checks (installed _66: 4 FAIL).

138. **2026-12-29 17:55-18:20: _67 NIGHTREIGN run: EAC 301, module in the game, still offline; EOS never makes the 0xE08 lookup. _68: Linux paths, +sync names, kept logs, launcher regenerated.**
   _67 run (owner, launch options EAC_LIBC_TRACE=1 ... WINE_EOS_HOLD_E08=15000): 301, no bootstrapper
   crash this time, no `module ioctl(` / `module signal(SIGSYS` lines (the module uses neither), no
   shim abort. In the game (01b4) the module hooks rtld r_debug_state (patched jmp, 75567.198) and the
   stand-in's mmap (mprotect 7/5 from caller 0x26838ee54); nothing touches ntdll/kernelbase/kernel32.
   EOS 1.19.0.7 (same DLL since Dec 25): Platform_Create at 75569.103, then LdrGetDllHandleEx
   ntdll/kernel32, env EOS_INVITEID .. EOS_USE_ANTICHEATCLIENTNULL, and at 75569.111 "Anti-cheat client
   not available": 0 "EOS GetProcAddress" lines, so the 0xE08 lookup and the 15 s hold never ran. EOS
   decides before any GetProcAddress; what it checks is not in the log yet.
   Differences seen: readlink(/proc/self/fd/N) of Steam's shm = /compat/linux/dev/shm/u1001-Shm_* (Linux:
   /dev/shm/...); glibc syscall(274 get_robust_list) -> shim fake empty list (fine).
   Earlier evidence lost: every run rewrites ~/steam-<appid>-<build>.log (the PLAN 131 log with the
   lookup is gone).
   _68: (1) stand-in lnx_view_path(): readlink and maps drop compat.linux.emul_path; eac_libc_gaps.c
   check 5 (installed _67 FAIL, new PASS). (2) patch-dlls_ntdll_unix_sync.c: NtOpenSection traces its
   name under +sync, like NtOpenEvent/NtOpenMutant (next run: +sync,+file,+reg in the game WINEDEBUG).
   (3) freebsd-run.sh keeps the last 3 logs per game in ~/proton-logs/ (waitforexitandrun only).
   (4) Found: the port never regenerated SUB_FILES on incremental builds, so _6x shipped the Dec 6
   freebsd-run.sh, without the Hearth Steam bridge (PLAN 103). Owner: keep plain launches; the bridge
   is now opt-in (PROTON_HEARTH_BRIDGE=1). rebuild-port.sh runs `make apply-slist`; package test
   launcher_freebsd-run.sh compares the shipped launcher with the template.
   Next: Linux reference capture (tools/linux-ref-capture/capture.sh, owner on Linux) vs this run.
