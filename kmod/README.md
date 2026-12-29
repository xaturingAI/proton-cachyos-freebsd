# Custom FreeBSD kernel work for Hearth

Everything we add to or change in the FreeBSD kernel lives here. Each
folder has its own README with build, install and test steps. Every kernel
code line is commented for humans.

## Loadable modules (kldload, no kernel rebuild)

| Folder | Module | What it does | Status (2026-12-27) |
|---|---|---|---|
| `ntsync/` | `ntsync.ko` | `/dev/ntsync`: Windows sync objects (the Linux ntsync ABI), used by Wine's inproc sync | loaded |
| `winesud/` | `winesud.ko` | `/dev/winesud`: Syscall User Dispatch, so raw NT syscalls from game code reach Wine instead of the kernel | loaded |
| `procvm/` | `procvm_linux.ko` | `process_vm_readv` / `process_vm_writev` for Linux programs | loaded |

## Patches to FreeBSD's own kernel source

| File in `kernel-patches/` | Touches | Install | Status (2026-12-27) |
|---|---|---|---|
| `patch-linux-mmap-fixed-noreplace.diff` | `linux_mmap.[ch]` → `linux_common.ko` only | swap one module and reboot | installed in `/boot/kernel.lkpi`, **active after the reboot** (stock module kept as `linux_common.ko.stock`) |
| `patch-fdescfs-linux-memfd-reopen.diff` | `fdesc_vnops.c` → `fdescfs.ko` only | swap module with Steam closed (no reboot) or reboot | installed and loaded 2026-12-27 (no reboot); test PASS |
| `patch-linux-pread-memfd.diff` | `linux_file.c` → `linux64.ko` (and `linux.ko`) | swap module with Steam closed (no reboot) or reboot | linux64 installed and loaded 2026-12-27 (no reboot); test PASS |
| `patch-linux-ptrace-cont.diff` | `linux_ptrace.c` → `linux64.ko` | swap module with Steam closed (no reboot) or reboot | CONT, GETSIGINFO, SETREGSET loaded 21:40 (tests PASS); FP regs + rax rule built 21:56, **not installed** |
| `patch-linux-proc-comm-sys-dmi.diff` | `linprocfs.c` → `linprocfs.ko`, `linsysfs.c` → `linsysfs.ko` | swap modules with Steam closed (no reboot) or reboot | installed and loaded 2026-12-27 (no reboot); test PASS |
| `patch-memfd-names.diff` | `uipc_shm.c`, `mman.h` | full kernel rebuild | compiled, not booted |
| `patch-linprocfs-maps-dev.diff` | `linprocfs.c` | full kernel rebuild | compiled, not booted |

Tests for the patches are in `kernel-patches/tests/`. Background is in
PLAN.md entries 88 and 114-122.

When you add something here, add a row to one of these tables.
