#!/usr/bin/env python3
"""Linux MAP_FIXED_NOREPLACE under FreeBSD's Linuxulator (Hearth PLAN 114).

Run it with a LINUX python3 (under the Linuxulator), for example inside a
Steam runtime chroot:

    /opt/steam-utils/bin/lsu-run-in-chroot SteamLinuxRuntime_4 \
        /usr/bin/python3 ~/Projects/Hearth/kmod/kernel-patches/tests/map_fixed_noreplace_test.py

Linux (4.17+) semantics checked here:
  1. mmap(addr, MAP_FIXED_NOREPLACE) on a free range maps exactly at addr.
  2. The same call again on that (now busy) range fails with EEXIST and
     does not map anything anywhere else.
Stock FreeBSD 15.1 treats the flag as a plain hint, so test 2 returns a
different address (FAIL). With kmod/kernel-patches/patch-linux-mmap-fixed-noreplace.diff
(linux_common.ko) both PASS.
"""
import ctypes
import errno
import sys

PROT_NONE = 0
MAP_PRIVATE = 0x02
MAP_ANONYMOUS = 0x20
MAP_NORESERVE = 0x4000
MAP_FIXED_NOREPLACE = 0x100000
MAP_FAILED = ctypes.c_void_p(-1).value
SIZE = 0x10000

libc = ctypes.CDLL(None, use_errno=True)
libc.mmap.restype = ctypes.c_void_p
libc.mmap.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int,
                      ctypes.c_int, ctypes.c_int, ctypes.c_long]
libc.munmap.argtypes = [ctypes.c_void_p, ctypes.c_size_t]

FLAGS = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE
failed = 0


def report(n, ok, what):
    global failed
    print(f"{n}: {'PASS' if ok else 'FAIL'}  {what}")
    failed += 0 if ok else 1


# Find a free, aligned address: map anywhere, remember it, unmap it.
probe = libc.mmap(None, SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)
if probe in (None, MAP_FAILED):
    sys.exit("cannot find a free range")
libc.munmap(probe, SIZE)

first = libc.mmap(probe, SIZE, PROT_NONE, FLAGS, -1, 0)
report(1, first == probe, f"free range: asked {probe:#x}, got {first or 0:#x}")

second = libc.mmap(probe, SIZE, PROT_NONE, FLAGS, -1, 0)
err = ctypes.get_errno()
if second not in (None, MAP_FAILED):
    report(2, False, f"busy range: mapped at {second:#x} instead of EEXIST")
    libc.munmap(second, SIZE)
else:
    report(2, err == errno.EEXIST, f"busy range: errno {err} ({errno.errorcode.get(err, '?')}), want EEXIST")

if first not in (None, MAP_FAILED):
    libc.munmap(first, SIZE)
sys.exit(1 if failed else 0)
