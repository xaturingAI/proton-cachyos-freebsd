#!/usr/bin/env python3
"""A general protection fault (#GP) in a Linux process under FreeBSD's
Linuxulator (Hearth PLAN 128, patch-linux-sendsig-gpfault.diff, linux64.ko).

Run it with a LINUX python3 inside a Steam runtime chroot:

    /opt/steam-utils/bin/lsu-run-in-chroot SteamLinuxRuntime_4 \\
        /usr/bin/python3 ~/Projects/Hearth/kmod/kernel-patches/tests/linux_gpfault_signal_test.py

Linux delivers a #GP (here: `hlt` in user mode) as SIGSEGV to the SIGSEGV
handler, with si_code SI_KERNEL (0x80), si_addr 0, REG_TRAPNO 13, and SIGSEGV
blocked while the handler runs. Stock FreeBSD ran the SIGBUS handler, said
si_code 3 and si_addr = rip, and left SIGSEGV unblocked: Easy Anti-Cheat's
in-game module faulted again and NIGHTREIGN died about a minute in.
  1. the SIGSEGV handler ran (not the SIGBUS one), with signo 11.
  2. si_code is 0x80 (SI_KERNEL).
  3. si_addr is 0.
  4. REG_TRAPNO is 13.
  5. SIGSEGV is blocked inside the handler.
"""
import ctypes, mmap, signal, sys

libc = ctypes.CDLL(None, use_errno=True)
libc.mmap.restype = ctypes.c_void_p
libc.mmap.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_long]
REG_RIP, REG_TRAPNO, MCONTEXT_OFF = 16, 20, 40
seen = {}
HANDLER = ctypes.CFUNCTYPE(None, ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p)


def make(which):
    @HANDLER
    def h(sig, info, uctx):
        si = ctypes.cast(info, ctypes.POINTER(ctypes.c_int32))
        cur = (ctypes.c_uint64 * 16)()
        libc.sigprocmask(0, None, ctypes.byref(cur))          # read the mask
        gregs = ctypes.cast(uctx + MCONTEXT_OFF, ctypes.POINTER(ctypes.c_uint64))
        seen.update(which=which, sig=sig, code=si[2],
                    addr=ctypes.cast(info + 16, ctypes.POINTER(ctypes.c_uint64))[0],
                    trapno=gregs[REG_TRAPNO], segv_blocked=bool(cur[0] & (1 << (11 - 1))))
        gregs[REG_RIP] += 1                                  # skip the 1-byte hlt
    return h


class SigAction(ctypes.Structure):
    _fields_ = [("handler", ctypes.c_void_p), ("mask", ctypes.c_ulong * 16),
                ("flags", ctypes.c_int), ("restorer", ctypes.c_void_p)]


keep = []
for signo, name in ((signal.SIGSEGV, "SIGSEGV"), (signal.SIGBUS, "SIGBUS")):
    h = make(name); keep.append(h)
    act = SigAction(); act.handler = ctypes.cast(h, ctypes.c_void_p); act.flags = 4   # SA_SIGINFO
    libc.sigaction(signo, ctypes.byref(act), None)

code = libc.mmap(None, mmap.PAGESIZE, 7, 0x22, -1, 0)     # rwx anonymous page
ctypes.memmove(code, b"\xf4\xc3", 2)                        # hlt; ret
ctypes.CFUNCTYPE(None)(code)()

failed = 0
for n, ok, what in (
        (1, seen.get("which") == "SIGSEGV" and seen.get("sig") == 11, f"handler {seen.get('which')} signo {seen.get('sig')} (want SIGSEGV handler, 11)"),
        (2, seen.get("code") == 0x80, f"si_code {seen.get('code', 0):#x} (want 0x80 SI_KERNEL)"),
        (3, seen.get("addr") == 0, f"si_addr {seen.get('addr', 0):#x} (want 0)"),
        (4, seen.get("trapno") == 13, f"REG_TRAPNO {seen.get('trapno')} (want 13)"),
        (5, seen.get("segv_blocked") is True, f"SIGSEGV blocked in handler: {seen.get('segv_blocked')} (want True)")):
    print(f"{n}: {'PASS' if ok else 'FAIL'}  {what}")
    failed += not ok
sys.exit(1 if failed else 0)
