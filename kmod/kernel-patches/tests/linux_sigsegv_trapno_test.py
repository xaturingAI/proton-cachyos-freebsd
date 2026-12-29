#!/usr/bin/env python3
"""Linux signal frame trap number for memory faults under FreeBSD's
Linuxulator (Hearth PLAN 125, kmod/kernel-patches/patch-linux-sendsig-trapno.diff,
linux64.ko and linux.ko).

Run it with a LINUX python3 inside a Steam runtime chroot:

    /opt/steam-utils/bin/lsu-run-in-chroot SteamLinuxRuntime_4 \\
        /usr/bin/python3 ~/Projects/Hearth/kmod/kernel-patches/tests/linux_sigsegv_trapno_test.py

Linux fills uc_mcontext.gregs[REG_TRAPNO] with the x86 trap number: 14 for
every page fault. Wine's segv_handler switches on it. The stock Linuxulator
wrote bsd_to_linux_trapcode(si_code) there instead: plain faults happened to
come out as 14 (FreeBSD's si_code for them is T_PAGEFLT), but a fault the
mapped object cannot serve (FreeBSD SIGBUS/BUS_OBJERR = 3, e.g. past the end
of a mapped file) came out as trap 3, and Wine killed NIGHTREIGN with
"segv_handler Got unexpected trap 3".
  1. write to a PROT_NONE page: REG_TRAPNO 14.
  2. REG_ERR has the write bit (2) set.
  3. write to a read-only file mapping (how Wine maps PE sections): 14.
  4. read past the end of a mapped file: REG_TRAPNO 14 (Linux also sends
     SIGBUS here; FreeBSD sends SIGSEGV, noted but not checked).
"""
import ctypes
import mmap
import os
import signal
import sys
import tempfile

libc = ctypes.CDLL(None, use_errno=True)
PAGE = mmap.PAGESIZE
REG_ERR, REG_TRAPNO = 19, 20            # glibc x86_64 gregs indexes
MCONTEXT_OFF = 40                       # uc_flags, uc_link, uc_stack (24)

libc.mmap.restype = ctypes.c_void_p
libc.mmap.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int,
                      ctypes.c_int, ctypes.c_int, ctypes.c_long]
libc.mprotect.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int]
libc.ftruncate.argtypes = [ctypes.c_int, ctypes.c_long]

state = {"fix": None}                   # what the handler does so the retry works
seen = {}

HANDLER = ctypes.CFUNCTYPE(None, ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p)


@HANDLER
def on_fault(sig, info, uctx):
    gregs = ctypes.cast(uctx + MCONTEXT_OFF, ctypes.POINTER(ctypes.c_uint64))
    seen.update(sig=sig, trapno=gregs[REG_TRAPNO], err=gregs[REG_ERR])
    kind, arg = state["fix"]
    if kind == "mprotect":
        libc.mprotect(arg, PAGE, 3)     # make the page writable
    else:
        libc.ftruncate(arg, 2 * PAGE)   # grow the file under the mapping


class SigAction(ctypes.Structure):
    _fields_ = [("handler", ctypes.c_void_p), ("mask", ctypes.c_ulong * 16),
                ("flags", ctypes.c_int), ("restorer", ctypes.c_void_p)]


act = SigAction()
act.handler = ctypes.cast(on_fault, ctypes.c_void_p)
act.flags = 4                           # SA_SIGINFO
libc.sigaction(signal.SIGSEGV, ctypes.byref(act), None)
libc.sigaction(signal.SIGBUS, ctypes.byref(act), None)


def fault(fix, action):
    seen.clear()
    state["fix"] = fix
    action()
    return dict(seen)


results = []
anon = libc.mmap(None, PAGE, 0, 0x22, -1, 0)              # PROT_NONE anon
r1 = fault(("mprotect", anon), lambda: ctypes.memset(anon, 0x41, 1))
results.append((r1.get("trapno") == 14, f"PROT_NONE write: signal {r1.get('sig')} trap {r1.get('trapno')} (want 14)"))
results.append((bool(r1.get("err", 0) & 2), f"REG_ERR {r1.get('err', 0):#x} (want write bit 0x2)"))

fd, path = tempfile.mkstemp()
os.write(fd, b"x" * PAGE)
ro = libc.mmap(None, PAGE, 1, 0x02, fd, 0)                # PROT_READ file
r3 = fault(("mprotect", ro), lambda: ctypes.memset(ro, 0x42, 1))
results.append((r3.get("trapno") == 14, f"read-only file write: signal {r3.get('sig')} trap {r3.get('trapno')} (want 14)"))

two = libc.mmap(None, 2 * PAGE, 1, 0x01, fd, 0)           # 2 pages over a 1-page file
r4 = fault(("ftruncate", fd), lambda: ctypes.c_char.from_address(two + PAGE).value)
results.append((r4.get("trapno") == 14, f"past end of file: signal {r4.get('sig')} trap {r4.get('trapno')} (want 14; Linux signal 7)"))
os.close(fd)
os.unlink(path)

for n, (ok, what) in enumerate(results, 1):
    print(f"{n}: {'PASS' if ok else 'FAIL'}  {what}")
sys.exit(0 if all(ok for ok, _ in results) else 1)
