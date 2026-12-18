# winesud.ko: Syscall User Dispatch for Wine on FreeBSD

Anti-cheat and DRM code in Windows games often runs the x86 `syscall`
instruction itself, with a **Windows** syscall number in `%eax`. Linux has
"Syscall User Dispatch" (`prctl(PR_SET_SYSCALL_USER_DISPATCH)`) so Wine can
catch those. FreeBSD has nothing like it, so the number goes to the FreeBSD
kernel:

- unused FreeBSD numbers: the game is killed with **SIGSYS (signal 12)**
  (Farlight 84: `pid ... (wine) ... exited on signal 12` in `/var/log/messages`)
- used numbers: the **wrong FreeBSD syscall runs** (Windows NtClose = 0x0f
  would run FreeBSD `chmod`, 0x0a would run `unlink`)

This module adds the missing feature. A Wine thread registers a *selector*
byte and some *allowed code ranges* through `/dev/winesud`. From then on, a
`syscall` from outside those ranges, made while the selector says BLOCK, is
**not run**. The thread gets SIGSYS with `si_code = 2`, and every register is
left unchanged, so Wine's SIGSYS handler can run the Windows syscall instead.
That is the same contract as on Linux.

## Files

| File | What it is |
|---|---|
| `winesud.c` | The driver. Start with the "READ THIS FIRST" comment. |
| `winesud.h` | The ioctl interface. Copied into Wine's `signal_x86_64.c` by the port patch: keep both identical. |
| `tests/winesud_test.c` | Userland tests doing exactly what Wine does. |

## Build, load, test

    make SYSDIR=$HOME/src/freebsd-src/sys     # kernel source must match the running kernel
    sudo kldload ./winesud.ko                  # creates /dev/winesud
    cd tests && cc -Wall -O1 -I.. -o winesud_test winesud_test.c -lpthread && ./winesud_test
    sudo kldunload winesud                     # refused (EBUSY) while a Wine program using it runs

## Load ntsync and winesud at every boot

    cd kmod/ntsync  && sudo make SYSDIR=$HOME/src/freebsd-src/sys install   # -> /boot/modules/ntsync.ko
    cd kmod/winesud && sudo make SYSDIR=$HOME/src/freebsd-src/sys install   # -> /boot/modules/winesud.ko
    sudo kldxref /boot/modules
    sudo sysrc kld_list+="ntsync winesud"

`kld_list` (in `/etc/rc.conf`) loads them early in boot, the same way
`nvidia-modeset` is loaded. Check after a reboot with `kldstat | grep -E 'ntsync|winesud'`.
Both create their `/dev` node with mode 0666, so the `nohearth-games` user can use them.

**After every kernel update** (`freebsd-update`, a new -pN), rebuild and
reinstall both modules against the matching kernel source. A module built for
another kernel may refuse to load, or misbehave.

## How Wine uses it (port patch `files/patch-dlls_ntdll_unix_signal__x86__64.c`)

- At startup, `winesud_init()` opens `/dev/winesud` and allows the code of
  `libsys`, `libc`, `libthr`, `ld-elf.so` and `ntdll.so`. Those make FreeBSD
  syscalls for Wine, some of them inside signal delivery before Wine's handler
  runs. The kernel also always allows the shared page (signal trampoline).
- Each Windows thread calls `WINESUD_IOC_ON` in `init_syscall_frame()` with
  its TEB selector byte (`TEB+0x340`, Wine's `syscall_dispatch`).
- The syscall dispatcher writes ALLOW on entry and BLOCK on return, and the
  signal handlers flip it too, exactly as Wine does on Linux.
- `sigsys_handler` (previously Linux/macOS only) sends a blocked syscall into
  `__wine_syscall_dispatcher` with `frame->rip = rip + 0xb`, exactly as on Linux:
  the dispatcher subtracts 0xb again after `prolog_end`, so the thread resumes
  right after `syscall`. (Returning `rip` without +0xb was a bug: PLAN.md item 7a.)
- Without the module, Wine prints `no /dev/winesud` (with `WINEDEBUG=+seh`)
  and runs as before.

## Limits

- 64-bit Windows code only. 32-bit code under WoW64 does not issue `syscall`
  the same way.
- Programs started with the shared page disabled (`elfctl -e +noshpage`) keep
  their signal trampoline on the stack, so it is not auto-allowed. Wine does
  not do this.
- Cost: one OSD lookup per syscall for every thread of a registered process,
  plus a range check and a 1-byte user read for registered threads.
  `winesud_test` prints the measured cost.
