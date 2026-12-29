#!/usr/bin/env python3
"""Large /proc/self/maps read in 4 KB chunks under FreeBSD's Linuxulator
(Hearth PLAN 128, linprocfs.ko).

Run it with a LINUX python3 inside a Steam runtime chroot:

    /opt/steam-utils/bin/lsu-run-in-chroot SteamLinuxRuntime_4 \\
        /usr/bin/python3 ~/Projects/Hearth/kmod/kernel-patches/tests/linux_maps_size_test.py

Easy Anti-Cheat's in-game module reads /proc/self/maps with read(fd, buf,
4096) until 0. In NIGHTREIGN (about 1950 mappings) it got only 36 KB.
  1. 3000 extra mappings: every one of them is in maps (4 KB reads).
  2. chunked reads give the same text as one big read.
"""
import ctypes, mmap, os, sys

libc = ctypes.CDLL(None, use_errno=True)
libc.mmap.restype = ctypes.c_void_p
libc.mmap.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_long]
PAGE = mmap.PAGESIZE
N = 3000
base = libc.mmap(None, 2 * N * PAGE, 0, 0x22, -1, 0)      # one PROT_NONE block
for i in range(N):                                         # every other page readable:
    libc.mprotect(ctypes.c_void_p(base + 2 * i * PAGE), PAGE, 1)   # N separate lines

def read_maps(chunk):
    fd = os.open("/proc/self/maps", os.O_RDONLY)
    out = b""
    while True:
        b = os.read(fd, chunk)
        if not b:
            break
        out += b
    os.close(fd)
    return out

small = read_maps(4096)
big = read_maps(16 << 20)
want = {base + 2 * i * PAGE for i in range(N)}
seen = {int(l.split(b"-")[0], 16) for l in small.splitlines()}
missing = len(want - seen)
failed = 0
for n, ok, what in (
        (1, missing == 0, f"4 KB reads: {len(small)} bytes, {len(small.splitlines())} lines, {missing} of {N} test mappings missing"),
        (2, len(small) == len(big), f"4 KB reads {len(small)} bytes vs one read {len(big)} bytes")):
    print(f"{n}: {'PASS' if ok else 'FAIL'}  {what}")
    failed += not ok
sys.exit(1 if failed else 0)
