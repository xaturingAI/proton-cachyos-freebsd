#!/usr/bin/env python3
"""Linux memfd names under FreeBSD's Linuxulator (Hearth PLAN 132,
patch-linux-memfd-names-modules.diff: linux64.ko, fdescfs.ko, linprocfs.ko).

Run it with a LINUX python3 inside a Steam runtime chroot:

    /opt/steam-utils/bin/lsu-run-in-chroot SteamLinuxRuntime_4 \\
        /usr/bin/python3 ~/Projects/Hearth/kmod/kernel-patches/tests/linux_memfd_names_test.py

Linux shows a memfd as "/memfd:<name> (deleted)": readlink of
/proc/self/fd/N and the name on its /proc/self/maps line, whose device and
inode are what fstat() reports. Easy Anti-Cheat's in-game module loads
itself from a memfd and lists /proc/self/fd and /proc/self/maps.
Stock FreeBSD: readlink "anon_inode:[unknown]", maps line "00:00 0", no name.
  1. readlink(/proc/self/fd/N) is "/memfd:hearth-test (deleted)".
  2. the mapping's maps line ends in "/memfd:hearth-test (deleted)".
  3. its device:inode equal fstat()'s.
"""
import ctypes, mmap, os, sys

fd = os.memfd_create("hearth-test")
os.ftruncate(fd, 4096)
st = os.fstat(fd)
m = mmap.mmap(fd, 4096)
addr = ctypes.addressof(ctypes.c_char.from_buffer(m))
link = os.readlink(f"/proc/self/fd/{fd}")
line = ""
for l in open("/proc/self/maps"):
    s, e = (int(x, 16) for x in l.split()[0].split("-"))
    if s <= addr < e:
        line = l.rstrip("\n")
want = "/memfd:hearth-test (deleted)"
parts = line.split(None, 5)
dev = tuple(int(x, 16) for x in parts[3].split(":")) if len(parts) > 3 else None
ino = int(parts[4]) if len(parts) > 4 else None
failed = 0
for n, ok, what in (
        (1, link == want, f"readlink: {link!r} (want {want!r})"),
        (2, line.endswith(want), f"maps: {line!r}"),
        (3, dev == (os.major(st.st_dev), os.minor(st.st_dev)) and ino == st.st_ino,
         f"maps dev:ino {dev}:{ino}, fstat {os.major(st.st_dev)}:{os.minor(st.st_dev)}:{st.st_ino}")):
    print(f"{n}: {'PASS' if ok else 'FAIL'}  {what}")
    failed += not ok
m.close()
sys.exit(1 if failed else 0)
