#!/usr/bin/env python3
"""Linux /proc/self/maps device field under FreeBSD's Linuxulator
(Hearth PLAN 124, kmod/kernel-patches/patch-linprocfs-maps-dev.diff, linprocfs.ko).

Run it with a LINUX python3 inside a Steam runtime chroot:

    /opt/steam-utils/bin/lsu-run-in-chroot SteamLinuxRuntime_4 \\
        /usr/bin/python3 ~/Projects/Hearth/kmod/kernel-patches/tests/linux_maps_dev_test.py

On Linux, each file-backed maps line carries the file's device (major:minor,
hex) and inode, the same values stat() returns, and code (Easy Anti-Cheat's
in-game module) matches the two. Stock linprocfs prints 00:00 for every line.
  1. the maps line of a file we mapped shows the inode stat() reports.
  2. its major:minor equals os.major/os.minor of stat().st_dev.
"""
import mmap
import os
import sys

failed = 0


def report(n, ok, what):
    global failed
    print(f"{n}: {'PASS' if ok else 'FAIL'}  {what}")
    failed += 0 if ok else 1


path = os.path.realpath(sys.executable)          # any regular file will do
st = os.stat(path)
with open(path, "rb") as f:
    m = mmap.mmap(f.fileno(), 0, prot=mmap.PROT_READ)
    line = None
    with open("/proc/self/maps") as maps:
        for l in maps:
            parts = l.split(None, 5)
            if len(parts) >= 5 and parts[4] == str(st.st_ino):
                line = l.rstrip("\n")
                break
    m.close()

if line is None:
    report(1, False, f"no maps line with inode {st.st_ino} for {path}")
    report(2, False, "skipped")
else:
    report(1, True, f"maps line found for inode {st.st_ino}")
    major, minor = (int(x, 16) for x in line.split()[3].split(":"))
    want = (os.major(st.st_dev), os.minor(st.st_dev))
    report(2, (major, minor) == want,
           f"maps dev {major:x}:{minor:x}, stat dev {want[0]:x}:{want[1]:x}")
sys.exit(1 if failed else 0)
