#!/usr/bin/env python3
"""Linux /proc/<pid>/comm and /sys/class/dmi/id under FreeBSD's Linuxulator
(Hearth PLAN 118, kmod/kernel-patches/patch-linux-proc-comm-sys-dmi.diff).

Run it with a LINUX python3, for example inside a Steam runtime chroot:

    /opt/steam-utils/bin/lsu-run-in-chroot SteamLinuxRuntime_4 \\
        /usr/bin/python3 ~/Projects/Hearth/kmod/kernel-patches/tests/linux_comm_dmi_test.py

Checks (what Easy Anti-Cheat's module reads):
  1. /proc/self/comm exists and matches status "Name:" (15 chars max + '\\n').
  2. prctl(PR_SET_NAME) changes /proc/self/comm.
  3. /proc/<getppid()>/comm is readable (EAC reads its parent's name).
  4. /sys/class/dmi/id/sys_vendor and product_name are readable and non-empty.
  5. /sys/class/dmi/id/product_serial is root-only (EACCES for a user), as on Linux.
  6. /sys/devices/virtual/dmi/id/product_name (Linux's real path) matches 4.
Stock FreeBSD 15.1: 1-6 FAIL (no such files).
"""
import ctypes
import errno
import os
import sys

failed = 0


def report(n, ok, what):
    global failed
    print(f"{n}: {'PASS' if ok else 'FAIL'}  {what}")
    failed += 0 if ok else 1


def read(path):
    with open(path) as f:
        return f.read()


try:
    comm = read("/proc/self/comm")
    name = [l.split(":", 1)[1].strip() for l in read("/proc/self/status").splitlines() if l.startswith("Name:")][0]
    report(1, comm == name[:15] + "\n", f"comm {comm!r}, status Name {name!r}")
except OSError as e:
    report(1, False, f"/proc/self/comm: {e}")

try:
    libc = ctypes.CDLL(None, use_errno=True)
    libc.prctl(15, b"hearth-comm", 0, 0, 0)            # PR_SET_NAME
    comm = read("/proc/self/comm")
    report(2, comm == "hearth-comm\n", f"after PR_SET_NAME: {comm!r}")
except OSError as e:
    report(2, False, f"/proc/self/comm: {e}")

try:
    pcomm = read(f"/proc/{os.getppid()}/comm")
    report(3, pcomm.endswith("\n") and len(pcomm) > 1, f"parent {os.getppid()} comm {pcomm!r}")
except OSError as e:
    report(3, False, f"/proc/{os.getppid()}/comm: {e}")

try:
    v, p = read("/sys/class/dmi/id/sys_vendor"), read("/sys/class/dmi/id/product_name")
    report(4, v.strip() != "" and p.strip() != "", f"sys_vendor {v.strip()!r}, product_name {p.strip()!r}")
except OSError as e:
    report(4, False, f"/sys/class/dmi/id: {e}")

try:
    read("/sys/class/dmi/id/product_serial")
    report(5, os.geteuid() == 0, "product_serial readable (want EACCES for a user)")
except OSError as e:
    report(5, e.errno == errno.EACCES, f"product_serial: {e.strerror} (want EACCES)")

try:
    a = read("/sys/devices/virtual/dmi/id/product_name")
    report(6, a == read("/sys/class/dmi/id/product_name"), f"devices/virtual product_name {a.strip()!r}")
except OSError as e:
    report(6, False, f"/sys/devices/virtual/dmi/id: {e}")

sys.exit(1 if failed else 0)
