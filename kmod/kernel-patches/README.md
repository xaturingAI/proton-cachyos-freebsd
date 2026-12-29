# Kernel patches for Wine/Proton and EAC (Hearth PLAN 88)

Small changes to FreeBSD's kernel that make Linux code (EAC's Linux
module under our Proton, Linux programs under the Linuxulator) see what
it sees on Linux. Each patch is optional: our Proton port works around
the same gaps in userland (eac-glibc stand-in). The kernel version fixes
them for every process, also across `exec`.

Like `kmod/` and `rtld/`, the patches are applied to **your** source
tree by you. Nothing here touches a checkout on its own. Every added
kernel line is commented.

| Patch | What it changes | Why |
|---|---|---|
| `patch-memfd-names.diff` | `sys/kern/uipc_shm.c`, `sys/sys/mman.h`: `memfd_create()` names are kept (`shm_memfd_name`, "memfd:&lt;name&gt;") and reported in `kinfo_file.kf_path` (procstat -f, `fcntl(F_KINFO)`) and `kinfo_vmentry.kve_path` (procstat -v) | Stock FreeBSD drops the name (`kern_shm_open2(..., const char *name __unused, ...)`). Linux shows `/memfd:<name> (deleted)` in `readlink /proc/<pid>/fd/N` and `/proc/<pid>/maps`. EAC's bootstrapper loads the in-game module from a memfd it creates in a child that then execs the game; without the name in the kernel, the game's view said `/memfd: (deleted)`. Also covers the Linuxulator's `memfd_create`. |
| `patch-linprocfs-maps-dev.diff` | `sys/compat/linprocfs/linprocfs.c`: `/proc/<pid>/maps` prints the mapped file's device (`va_fsid`) as major:minor, encoded as the Linuxulator's `stat()` encodes `st_dev` | linprocfs printed literal `0, 0`, so a maps line never matched `stat()` of the same file. |
| `patch-linux-mmap-fixed-noreplace.diff` | `sys/compat/linux/linux_mmap.[ch]` (module `linux_common.ko`): Linux `MAP_FIXED_NOREPLACE` (0x100000) becomes `MAP_FIXED \| MAP_EXCL`, and a clash on a busy range returns `EEXIST` | Stock FreeBSD drops the flag and treats the address as a hint, so the mapping lands elsewhere. Wine's 32-bit `reserve_area()` then fills the whole 4 GB space and Valve's Linux Proton cannot even start wineserver (`could not exec wineserver`, PLAN 114). glibc and other Linux programs use the flag too. |
| `patch-fdescfs-linux-memfd-reopen.diff` | `sys/fs/fdescfs/fdesc_vnops.c` (module `fdescfs.ko`): a Linux process opening a memfd/shm descriptor through `/dev/fd/N` (Linux `/proc/self/fd/N`, a symlink to `/dev/fd` in linprocfs) gets a new open file at offset 0, as on Linux | Stock fdescfs `dup()`s the descriptor, so the new fd shares the old offset (the end, after writing). glibc's `dlopen("/proc/self/fd/N")` then reads nothing: "file too short". Easy Anti-Cheat loads its Linux module exactly this way: EAC error 206 "Failed to load the anti-cheat module" under Valve's Linux Proton (PLAN 116). |
| `patch-linux-pread-memfd.diff` | `sys/compat/linux/linux_file.c` (modules `linux64.ko`, `linux.ko`): `linux_pread()` returns the successful read when the fd has no vnode (memfd/shm) | Stock code runs `fgetvp()` after every successful `pread` to return EISDIR for directories; for a memfd `fgetvp` fails with EINVAL, so every `pread` on a memfd failed. glibc's `dlopen` preads program headers that are past its first 832-byte read: EAC's module (headers at 0xba34c0) failed with 206 (PLAN 117). |
| `patch-linux-sendsig-trapno.diff` | `sys/amd64/linux/linux_sysvec.c` (`linux64.ko`), `sys/amd64/linux32/linux32_sysvec.c` (`linux.ko`): the Linux signal frame's `REG_TRAPNO` is the trap number (`ksi_trapno`), not the si_code | Stock code wrote `bsd_to_linux_trapcode(ksi_code)`. A fault FreeBSD reports as SIGBUS/BUS_OBJERR (3), e.g. reading past the end of a mapped file, reached Wine as "trap 3", and Wine killed NIGHTREIGN ("segv_handler Got unexpected trap 3") about a minute in (PLAN 125). i386's old-style sendsig already used ksi_trapno. Also (PLAN 128, linux64.ko): a general protection fault (FreeBSD SIGBUS/BUS_OBJERR, trap 9) now runs the **SIGSEGV** handler with SIGSEGV blocked, si_code SI_KERNEL and si_addr 0, as Linux does. EAC's in-game module runs such an instruction about a minute in; with FreeBSD's answer its handler faulted and NIGHTREIGN died (signal 11). Test: `tests/linux_gpfault_signal_test.py`. |
| `patch-linux-kill-stopped-tracee.diff` | `sys/compat/linux/linux_signal.c` (`linux64.ko`, `linux.ko`): a Linux tracer's SIGKILL (kill/tkill/tgkill) to its own ptrace-stopped tracee becomes PT_KILL, so the tracee dies at once as on Linux | Stock FreeBSD queues the SIGKILL and leaves the tracee stopped until the debugger resumes it; `kill(child, SIGKILL); waitpid(child)` hangs. EAC's anti-debug check ends its traced helper this way (PLAN 126). Test: `tests/ptrace_cont_test.py` check 7. |
| `patch-linux-memfd-names-modules.diff` | `linux_file.c` (`linux64.ko`): `memfd_create` keeps the name as the shm object's `shm_path` ("memfd:<name>", interned, never freed: the kernel frees shm_path only for named shm); `fdesc_vnops.c` (`fdescfs.ko`): readlink of a memfd fd = `/memfd:<name> (deleted)`; `linprocfs.c` (`linprocfs.ko`): a memfd maps line carries that name and fstat()'s device and inode | Linux shows memfds by name everywhere; FreeBSD said `anon_inode:[unknown]` and `00:00 0`. EAC's in-game module loads itself from a memfd and lists /proc/self/fd and /proc/self/maps (PLAN 132). Whole-file diffs of the three files: they include the earlier patches to the same files (pread, memfd reopen, comm, maps device). Test `tests/linux_memfd_names_test.py` (stock 0/3). Kernel version for upstream: `patch-memfd-names.diff`. |
| `patch-linux-proc-comm-sys-dmi.diff` | `sys/compat/linprocfs/linprocfs.c` (`linprocfs.ko`): adds `/proc/<pid>/comm`; `sys/compat/linsysfs/linsysfs.c` (`linsysfs.ko`): adds `/sys/class/dmi/id/*` from the `smbios.*` kenv (serials/uuid mode 0400) | Both exist on every Linux system. EAC's module reads `/proc/<getppid()>/comm` and the DMI ids before reporting to EAC's servers; without them the server reply ends in 208 "Launch Error: 256" (PLAN 118). Our native Wine port fakes the same files. |
| `patch-linux-ptrace-cont.diff` | `sys/compat/linux/linux_ptrace.c` (`linux64.ko`): Linux `PTRACE_CONT`/`PTRACE_SINGLESTEP` clear the tracee's syscall-stop events first | FreeBSD's `PT_SYSCALL` is sticky (`p_ptevents`), Linux decides per resume. After `PTRACE_SYSCALL` then `PTRACE_CONT`, a Linux tracer got another syscall stop instead of the next real event (exec). EAC's anti-debug check then killed its child: 210 "Unexpected error (#1)" (PLAN 119). Also `PTRACE_GETSIGINFO` at exec/syscall stops: FreeBSD has no siginfo there and returned EINVAL; now builds Linux's SIGTRAP siginfo (code 0x405 / 0x85, PLAN 120). And `PTRACE_SETREGSET` (NT_PRSTATUS) did not exist (EINVAL); EAC uses it after its int3 breakpoint (PLAN 121). FP registers (`GETREGSET`/`SETREGSET` NT_PRFPREG, `PTRACE_GET/SETFPREGS`: FreeBSD's amd64 `struct fpreg` is the same 512-byte FXSAVE image) and a tracer-set `rax` outside syscall-entry stops (was overwritten by `orig_rax`) (PLAN 122). And `PTRACE_TRACEME` lifts the caller's own P2_NOTRACE first: the Linuxulator maps `prctl(PR_SET_DUMPABLE, 0)` to PROC_TRACE_CTL disable, after which `p_candebug()` refused even the TRACEME tracer (EPERM). EAC's helper does exactly that: the 210 "#1" that passed only under ktrace (PLAN 127, test check 8). |
| `patch-linux-net-view.diff` | The network as Linux programs see it (PLAN 135). `linsysfs_net.c` (`linsysfs.ko`): `/sys/class/net/<if>/operstate` (up/down/unknown) and `carrier` (1/0, EINVAL while admin-down). `linprocfs.c` (`linprocfs.ko`): `/proc/net/tcp`, `tcp6`, `udp`, `udp6`, `unix`, `if_inet6`, `arp` in Linux 6.x format, read through the sysctls netstat/sockstat/arp use (`net.inet.*.pcblist`, `net.local.*.pcblist`, NET_RT_FLAGS), so no socket locks are taken here. `fdesc_vnops.c` (`fdescfs.ko`): readlink of a socket fd = `socket:[<inode>]`, the same number as the tables' inode column (`linux_sockino.h`, new). `linux_socket.[ch]` (`linux64.ko`, `linux.ko`): `IP_MTU_DISCOVER`/`IPV6_MTU_DISCOVER` (DO/PROBE -> `IP_DONTFRAG`/`IPV6_DONTFRAG`, TCP accepts all), `IP_PKTINFO` (-> `IP_RECVDSTADDR`+`IP_RECVIF`, merged back into one Linux `in_pktinfo` in recvmsg; sendmsg `IP_PKTINFO` -> `IP_SENDSRCADDR`), `SO_PRIORITY` (checked as Linux: 0..6, else EPERM unless privileged; no effect, get = 0), `TCP_INFO` (FreeBSD `TCP_INFO` re-laid out as Linux's 248-byte struct: state numbers, cwnd/ssthresh in segments) | Stock: all seven `/proc/net` files ENOENT, operstate/carrier ENOENT, sockets read back as `anon_inode:[unknown]`, the four options ENOPROTOOPT/EINVAL. Wine's Linux build answers GetTcpTable/GetUdpTable/GetIpNetTable/owner PIDs from these files; Steam, glibc, ss/netstat use them. Applies on top of `patch-linux-memfd-names-modules.diff` (fdescfs, linprocfs). Test `tests/linux_net_view_test.py` (14 checks). Not on EAC's online path (PLAN 134). |

Kernel ABI note: `patch-memfd-names.diff` adds a field to `struct shmfd`.
Build kernel and modules together (buildkernel does), as for any kernel
source change.

## Apply, build, install

Against the tree your kernel is built from (`uname -v` shows
`/usr/obj/usr/src/...`, so `/usr/src` here):

    cd /usr/src
    patch -p1 --dry-run < ~/Projects/Hearth/kmod/kernel-patches/patch-memfd-names.diff
    patch -p1 --dry-run < ~/Projects/Hearth/kmod/kernel-patches/patch-linprocfs-maps-dev.diff
    sudo patch -p1 < ~/Projects/Hearth/kmod/kernel-patches/patch-memfd-names.diff
    sudo patch -p1 < ~/Projects/Hearth/kmod/kernel-patches/patch-linprocfs-maps-dev.diff
    sudo make -j8 buildkernel KERNCONF=GENERIC
    sudo make installkernel KERNCONF=GENERIC
    sudo shutdown -r now

(Same KERNCONF you use now; your running kernel says GENERIC.) The old
kernel stays as `/boot/kernel.old`: at the loader menu, "Boot Options" ->
kernel.old, if anything goes wrong.

Undo: `sudo patch -p1 -R < ...` for each, rebuild, reinstall.

## Test

    cc -o /tmp/memfd_names_test ~/Projects/Hearth/kmod/kernel-patches/tests/memfd_names_test.c
    /tmp/memfd_names_test

Stock kernel (2026-12-26): 1, 2, 3, 5 FAIL (no name, "anon", 00:00).
Patched kernel: PASS.

Checked so far: both patches apply to `ath10k-lkpi-fixes` (releng/15.1);
`linprocfs.ko` builds with `-Werror`; patched `uipc_shm.c` compiles with
the kernel's flags and `-Werror`. Not yet booted.

## linux_common.ko only (MAP_FIXED_NOREPLACE, no kernel rebuild)

`patch-linux-mmap-fixed-noreplace.diff` touches only code built into
`linux_common.ko` on amd64 (shared by `linux.ko` and `linux64.ko`), so the
module alone can be replaced. A patched build (from `~/src/freebsd-src`,
which contains the running kernel's commit 3eb35a58c777 with no later
changes under sys/compat/linux, sys/vm, sys/sys, sys/kern) is at
`~/src/sys-noreplace/sys/modules/linux_common/linux_common.ko`.
Rebuild it with:

    cd ~/src/sys-noreplace/sys/modules/linux_common
    make SRCTOP=$HOME/src/sys-noreplace SYSDIR=$HOME/src/sys-noreplace/sys

Install (the running kernel loads modules from /boot/kernel.lkpi):

    sudo cp -p /boot/kernel.lkpi/linux_common.ko /boot/kernel.lkpi/linux_common.ko.stock
    sudo install -m 555 -o root -g wheel ~/src/sys-noreplace/sys/modules/linux_common/linux_common.ko /boot/kernel.lkpi/linux_common.ko
    sudo kldxref /boot/kernel.lkpi
    sudo shutdown -r now

Undo: copy `linux_common.ko.stock` back, `kldxref`, reboot.

Test (Linux python3, e.g. in a Steam runtime chroot):

    /opt/steam-utils/bin/lsu-run-in-chroot SteamLinuxRuntime_4 /usr/bin/python3 ~/Projects/Hearth/kmod/kernel-patches/tests/map_fixed_noreplace_test.py

Stock module (2026-12-27): 1 PASS, 2 FAIL (busy range mapped at another
address). Patched: both PASS. Built with the kernel's flags and -Werror;
not yet loaded.

## fdescfs.ko only (Linux memfd reopen, no kernel rebuild)

`patch-fdescfs-linux-memfd-reopen.diff` touches only `fdescfs.ko`. Built
(kernel flags, -Werror) at `~/src/sys-noreplace/sys/modules/fdescfs/fdescfs.ko`:

    cd ~/src/sys-noreplace/sys/modules/fdescfs
    make SRCTOP=$HOME/src/sys-noreplace SYSDIR=$HOME/src/sys-noreplace/sys

The module can be swapped **without a reboot**, but only when no fdescfs is
mounted. Close Steam first, then:

    /opt/steam-utils/bin/lsu-umount        # Steam's chroot mounts (safe only with Steam closed)
    sudo cp -p /boot/kernel.lkpi/fdescfs.ko /boot/kernel.lkpi/fdescfs.ko.stock
    sudo install -m 555 -o root -g wheel ~/src/sys-noreplace/sys/modules/fdescfs/fdescfs.ko /boot/kernel.lkpi/fdescfs.ko
    sudo kldxref /boot/kernel.lkpi
    sudo umount /compat/linux/dev/fd /dev/fd
    sudo kldunload fdescfs && sudo kldload fdescfs
    sudo mount /dev/fd
    sudo mount -t fdescfs -o nocover,linrdlnk fdescfs /compat/linux/dev/fd

(If `kldunload` says busy, something still has an fdescfs mount: check
`mount | grep fdescfs`. A reboot also loads the new module.)

Undo: copy `fdescfs.ko.stock` back and repeat the unmount/reload steps.

Test (Linux python3, in a Steam runtime chroot, Steam running):

    /opt/steam-utils/bin/lsu-run-in-chroot SteamLinuxRuntime_4 /usr/bin/python3 ~/Projects/Hearth/kmod/kernel-patches/tests/memfd_proc_fd_reopen_test.py

Stock module (2026-12-27): 1, 2, 3 FAIL (reads b'', offset moved, dlopen
"file too short"). Patched (loaded 2026-12-27 19:10, no reboot): 1, 2 PASS; 3 needs linux64.ko too.

## linux64.ko only (Linux pread on a memfd + PTRACE_CONT, no kernel rebuild)

The current build carries both `patch-linux-pread-memfd.diff` and
`patch-linux-ptrace-cont.diff` (same module, same swap steps below).

`patch-linux-pread-memfd.diff` changes `linux_file.c`, built into
`linux64.ko` (64-bit Linux programs; the same fix in `linux.ko` would cover
32-bit ones, not built yet). Built (kernel flags, -Werror) at
`~/src/sys-noreplace/sys/modules/linux64/linux64.ko`:

    cd ~/src/sys-noreplace/sys/modules/linux64
    make SRCTOP=$HOME/src/sys-noreplace SYSDIR=$HOME/src/sys-noreplace/sys

(`~/src/sys-noreplace/include` is a symlink to /usr/include: the vDSO part
is compiled with `-I${SRCTOP}/include`.)

Swap without a reboot, only when no 64-bit Linux program runs (Steam closed;
`procvm_linux.ko` depends on it):

    sudo cp -p /boot/kernel.lkpi/linux64.ko /boot/kernel.lkpi/linux64.ko.stock
    sudo install -m 555 -o root -g wheel ~/src/sys-noreplace/sys/modules/linux64/linux64.ko /boot/kernel.lkpi/linux64.ko
    sudo kldxref /boot/kernel.lkpi
    sudo kldunload procvm_linux
    sudo kldunload linux64
    sudo kldload linux64
    sudo kldload procvm_linux

If `kldunload linux64` says busy, a Linux program still runs
(`ps -axo pid,emul,comm | grep linux`). A reboot also loads it.
Undo: copy `linux64.ko.stock` back and repeat.

Tests: `tests/memfd_proc_fd_reopen_test.py` check 3 (stock: EINVAL);
`tests/ptrace_cont_test.py` (run with `python3 -u`; pread-only module
2026-12-27: 1 PASS, 2 FAIL; PTRACE_CONT module 20:45: 1, 2 PASS, 3, 4 FAIL
EINVAL from GETSIGINFO; GETSIGINFO module 21:10: 1-4 PASS, 5 FAIL EINVAL
from SETREGSET; SETREGSET module 21:40: 1-5 PASS, 6 FAIL EINVAL from
NT_PRFPREG; build 21:56 adds FP regs and the rax rule).

## linprocfs.ko + linsysfs.ko (comm and DMI, no kernel rebuild)

Built (kernel flags, -Werror) at `~/src/sys-noreplace/sys/modules/{linprocfs,linsysfs}/`.
Swap without a reboot, with Steam closed (both are mounted in Steam's chroot):

    /opt/steam-utils/bin/lsu-umount        # only with Steam closed
    sudo cp -p /boot/kernel.lkpi/linprocfs.ko /boot/kernel.lkpi/linprocfs.ko.stock
    sudo cp -p /boot/kernel.lkpi/linsysfs.ko /boot/kernel.lkpi/linsysfs.ko.stock
    sudo install -m 555 -o root -g wheel ~/src/sys-noreplace/sys/modules/linprocfs/linprocfs.ko /boot/kernel.lkpi/linprocfs.ko
    sudo install -m 555 -o root -g wheel ~/src/sys-noreplace/sys/modules/linsysfs/linsysfs.ko /boot/kernel.lkpi/linsysfs.ko
    sudo kldxref /boot/kernel.lkpi
    sudo umount /compat/linux/proc /compat/linux/sys
    sudo kldunload linprocfs
    sudo kldunload linsysfs
    sudo kldload linprocfs
    sudo kldload linsysfs
    sudo mount -t linprocfs -o nocover linprocfs /compat/linux/proc
    sudo mount -t linsysfs -o nocover linsysfs /compat/linux/sys

Test: `tests/linux_comm_dmi_test.py` (stock 2026-12-27: 1-5 FAIL; first
patched build loaded 20:15: 1-5 PASS). Second build (20:28) adds
`/sys/devices/virtual/dmi/id` (check 6): swap linsysfs.ko again.
Undo: copy the `.stock` files back and repeat the unmount/reload steps.

### linprocfs.ko now also has the maps device fix; linux64.ko the trap number fix

- `linprocfs.ko` (built 22:35) = comm + `patch-linprocfs-maps-dev.diff`.
  Loaded 2026-12-27 22:44; `tests/linux_maps_dev_test.py` PASS.
- `linux64.ko` (built 22:49) = pread + ptrace + `patch-linux-sendsig-trapno.diff`.
  `tests/linux_sigsegv_trapno_test.py`: current module 1-3 PASS, 4 FAIL
  (past end of file: trap 3). Same swap steps as "linux64.ko only".
- `linux.ko` (32-bit, built 22:49) carries the trap fix for 32-bit games;
  not needed for NIGHTREIGN, swap later (no ptrace code in that module).

### Swap linux64 + fdescfs + linprocfs together (PLAN 132, no reboot)

Steam fully exited (menu > Exit, wait ~15 s), then:

    ps -axo pid,emul,comm | grep -i linux       # must print nothing
    /opt/steam-utils/bin/lsu-umount              # Steam's chroot mounts (only with Steam closed)
    sudo install -m 555 -o root -g wheel ~/src/sys-noreplace/sys/modules/linux64/linux64.ko /boot/kernel.lkpi/linux64.ko
    sudo install -m 555 -o root -g wheel ~/src/sys-noreplace/sys/modules/fdescfs/fdescfs.ko /boot/kernel.lkpi/fdescfs.ko
    sudo install -m 555 -o root -g wheel ~/src/sys-noreplace/sys/modules/linprocfs/linprocfs.ko /boot/kernel.lkpi/linprocfs.ko
    sudo kldxref /boot/kernel.lkpi
    sudo kldunload systrace_linux systrace_linux32   # only if loaded
    sudo kldunload procvm_linux
    sudo kldunload linux64 && sudo kldload linux64
    sudo kldload procvm_linux
    sudo umount /compat/linux/dev/fd /dev/fd
    sudo kldunload fdescfs && sudo kldload fdescfs
    sudo mount /dev/fd
    sudo mount -t fdescfs -o nocover,linrdlnk fdescfs /compat/linux/dev/fd
    sudo umount /compat/linux/proc
    sudo kldunload linprocfs && sudo kldload linprocfs
    sudo mount -t linprocfs -o nocover linprocfs /compat/linux/proc
    kldstat | grep -E 'linux64|fdescfs|linprocfs'   # all three ids change
