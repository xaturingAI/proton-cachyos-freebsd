#!/usr/bin/env python3
"""Linux open("/proc/self/fd/N") on a memfd under FreeBSD's Linuxulator
(Hearth PLAN 116, kmod/kernel-patches/patch-fdescfs-linux-memfd-reopen.diff).

Run it with a LINUX python3, for example inside a Steam runtime chroot:

    /opt/steam-utils/bin/lsu-run-in-chroot SteamLinuxRuntime_4 \\
        /usr/bin/python3 ~/Projects/Hearth/kmod/kernel-patches/tests/memfd_proc_fd_reopen_test.py

Linux semantics checked here (what Easy Anti-Cheat's module loader needs):
  1. open("/proc/self/fd/N") on a memfd we just wrote to is a NEW open file:
     it reads the data from offset 0 (stock FreeBSD dup()s the fd, so the
     read starts at the end and returns nothing).
  2. Seeking the new fd does not move the original fd's offset.
  3. pread() on a memfd returns the data (stock Linuxulator: EINVAL after a
     successful read, because linux_pread looks for a vnode; PLAN 117,
     patch-linux-pread-memfd.diff in linux64.ko).
  4. dlopen("/proc/self/fd/N") of a real shared library copied into a memfd
     works (stock FreeBSD: "file too short", then EINVAL from pread; EAC
     error 206). Needs both patches.
"""
import ctypes
import ctypes.util
import os
import sys

failed = 0


def report(n, ok, what):
    global failed
    print(f"{n}: {'PASS' if ok else 'FAIL'}  {what}")
    failed += 0 if ok else 1


data = b"\x7fELF hearth memfd test"
fd = os.memfd_create("hearth-test")
os.write(fd, data)                      # offset of fd is now len(data)
path = f"/proc/self/fd/{fd}"

new = os.open(path, os.O_RDONLY)
got = os.read(new, len(data))
report(1, got == data, f"reopen reads from 0: got {got!r}")

os.lseek(new, 0, os.SEEK_SET)
pos = os.lseek(fd, 0, os.SEEK_CUR)
report(2, pos == len(data), f"original offset unchanged: {pos} (want {len(data)})")
os.close(new)

try:
    got = os.pread(fd, 4, 0)
    report(3, got == data[:4], f"pread on a memfd: got {got!r}")
except OSError as e:
    report(3, False, f"pread on a memfd: {e}")

# Copy a small real library (libm) into a fresh memfd and dlopen it by path.
libm = ctypes.util.find_library("m") or "libm.so.6"
src = None
for d in ("/usr/lib/x86_64-linux-gnu", "/lib/x86_64-linux-gnu", "/usr/lib64", "/lib64"):
    if os.path.exists(os.path.join(d, libm)):
        src = os.path.join(d, libm)
        break
if src is None:
    report(4, False, f"cannot find {libm} to copy")
else:
    lib_fd = os.memfd_create("hearth-libm")
    with open(src, "rb") as f:
        os.write(lib_fd, f.read())      # offset at the end, as EAC leaves it
    libc = ctypes.CDLL(None)
    libc.dlopen.restype = ctypes.c_void_p
    libc.dlopen.argtypes = [ctypes.c_char_p, ctypes.c_int]
    libc.dlerror.restype = ctypes.c_char_p
    handle = libc.dlopen(f"/proc/self/fd/{lib_fd}".encode(), 2)  # RTLD_NOW
    err = libc.dlerror() if not handle else None
    report(4, bool(handle), f"dlopen(/proc/self/fd/N) of {src}: {err or 'ok'}")

sys.exit(1 if failed else 0)
