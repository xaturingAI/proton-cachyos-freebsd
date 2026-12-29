# proton-cachyos Windows-side regression tests

Small Windows programs run under Wine. Build them from the port's Wine work
tree (WRKDIRPREFIX=~/src/work-full), with the port's `.bin` (clang19/lld-link19)
first in PATH:

    B=~/src/work-full$PWD/work; W=$B/wine-cachyos-*; X=x86_64-windows
    cd $W && PATH=$B/.bin:$PATH tools/winegcc/winegcc -b x86_64-windows \
      --winebuild tools/winebuild/winebuild -Iinclude -mconsole -nodefaultlibs \
      -o /tmp/t.exe <test>.c -Ldlls/winecrt0/$X -Ldlls/ucrtbase/$X \
      -Ldlls/kernel32/$X -Ldlls/ntdll/$X -Ldlls/ole32/$X -Ldlls/uuid/$X \
      -lwinecrt0 -lucrtbase -lkernel32 -lntdll -lole32 -luuid

Run with a throwaway prefix: `WINEPREFIX=/tmp/pfx DISPLAY=:0 <wine> /tmp/t.exe`
(installed: /usr/local/proton-cachyos/files/bin/wine; patched tree: `$W/wine`).

| Test | Checks | Before fix | After fix |
|---|---|---|---|
| d3dkmt_queryregistry.c | KMTQAITYPE_QUERYREGISTRY (type 48) answered like Windows (PLAN 35/36) | FAIL x4 (0xc0000002) | PASS |
| audio_driver_pick.c | mmdevapi picks `pulse` when a server is up (run with WINEDEBUG=+mmdevapi); OSS with `PULSE_SERVER=unix:/nonexistent` | `oss` | `pulse`; fallback `oss` |
| job_kill_on_close_self.c | a process closing the last handle of its own kill-on-close job dies, wineserver survives (PLAN 37) | wineserver SIGSEGV in close_handle | PASS |
| read_process_memory.c | ReadProcessMemory/WriteProcessMemory on another Wine process: 2000 x 4 KiB reads timed, write + read back, unmapped read fails (PLAN 82) | PASS, 25.4 us/read via /proc/<pid>/mem | PASS, 20.7 us/read via procvm.ko (ktrace: 2003 `lkmnosys` = procvm calls) |
| topdown_alloc.c | 256 x 1 MiB MEM_TOP_DOWN reservations near the top of user space; count `err:virtual:try_map_free_area` lines with WINEDEBUG=err+virtual (PLAN 83) | PASS but 273 `Cannot allocate memory` errors (_41) | PASS, 0 errors (_42, old and fresh prefix) |
| bluetooth_no_radio.c | winebth service RUNNING and BluetoothFindFirstRadio = none / ERROR_NO_MORE_ITEMS, as Windows without an adapter (PLAN 84) | FAIL: `ZwLoadDriver ... winebth: c00000e5`, service STOPPED (_42) | PASS, no winebth error (_43, old and fresh prefix) |
| eac_proc_fd.c | native test, `c6-shim-env ./eac_proc_fd <eac-glibc/libc.so.6>`: stand-in readlink/readlinkat/realpath of /proc/self/fd/N (file, memfd, socket, closed fd), glibc syscall() (89, 39, 186, 319, unknown 449) (PLAN 84) | readlink EACCES (shim) / EINVAL (raw); unknown syscall() aborts | PASS, 13 checks (_43) |
| eac_proc_maps.c | native test, `c6-shim-env ./eac_proc_maps <eac-glibc/libc.so.6> <small .so>`: /proc/self/maps through the stand-in (Linux open): line format/column 73, file dev:inode = stat(), s/p, anonymous offset 0, [stack], no libc path but the stand-in, memfd module named, readlink of the fd (PLAN 85) | linprocfs text: 00:00 everywhere, FreeBSD libc.so.7 visible | PASS, 7 checks (_44) |
| eac_net.c | native test, `c6-shim-env ./eac_net <eac-glibc dir>`: netfix set/getsockopt at Linux SOL_TCP/SOL_IP/SOL_IPV6 (NODELAY, CORK, KEEPIDLE, KEEPCNT, USER_TIMEOUT, QUICKACK, unknown -> 92; V6ONLY; IP_TTL, IP_RECVERR), SO_ERROR = Linux 111 after a refused connect, stand-in connect errno 111, getaddrinfo (PLAN 86) | IP_TTL/RECVERR fail, SO_ERROR 61, connect errno 61 (FreeBSD numbers) | PASS, 14 checks (_45) |
| eac_libc_gaps.c | native test, `c6-shim-env ./eac_libc_gaps <eac-glibc/libc.so.6>`: stand-in uname = Linux 6.12.0 (as syscall 63), signal with Linux numbers (10, 34 -> handler gets Linux number; 17 SIG_IGN; 16 EINVAL), ioctl FIONREAD / unknown TCGETS -> ENOTTY no abort, opendir errno 40/36 (PLAN 137); readlink of a /compat/linux/dev/shm file = /dev/shm/... (PLAN 138) | symbols missing; shim: uname FreeBSD, signal(10) assert abort, unknown ioctl abort, errno 62/63 | PASS, 17 checks |
| eac_netfix_exec.c (PLAN 88 part) | a memfd made through the stand-in keeps its name across netfix's re-exec (EAC_STANDIN_MEMFDS) | _46: `/memfd: (deleted)` FAIL | PASS (_47) |
| ../../../kmod/kernel-patches/tests/memfd_names_test.c | kernel patches: memfd name in F_KINFO, in another process's fd table, in the VM map; linprocfs maps device != 00:00 | stock kernel: 1,2,3,5 FAIL | patched kernel: not booted yet |
