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
