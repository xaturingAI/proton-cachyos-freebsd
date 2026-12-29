#!/usr/bin/env python3
"""Linux PTRACE_CONT after PTRACE_SYSCALL under FreeBSD's Linuxulator
(Hearth PLAN 119, kmod/kernel-patches/patch-linux-ptrace-cont.diff, linux64.ko).

Run it with a LINUX python3, for example inside a Steam runtime chroot:

    /opt/steam-utils/bin/lsu-run-in-chroot SteamLinuxRuntime_4 \\
        /usr/bin/python3 ~/Projects/Hearth/kmod/kernel-patches/tests/ptrace_cont_test.py

Replays the start of Easy Anti-Cheat's anti-debug check:
  child: PTRACE_TRACEME, raise(SIGSTOP), a few syscalls, execve(/bin/true)
  parent: wait (SIGSTOP) -> SETOPTIONS(TRACESYSGOOD|TRACEEXEC) -> PTRACE_SYSCALL
          -> wait (syscall stop, SIGTRAP|0x80) -> PTRACE_CONT -> wait
  1. the first PTRACE_SYSCALL stop is a syscall stop (SIGTRAP|0x80)
  2. after PTRACE_CONT the next stop is the EXEC event (SIGTRAP | 4<<8), as on
     Linux. Stock FreeBSD: another syscall stop (PT_SYSCALL is sticky).
  3. PTRACE_GETSIGINFO at the syscall stop: si_signo SIGTRAP, si_code 0x85.
  4. PTRACE_GETSIGINFO at the exec stop: si_signo SIGTRAP, si_code 0x405,
     si_pid = child (EAC calls this there). Stock FreeBSD: EINVAL (no
     siginfo for exec/syscall stops; PLAN 120, same patch file).
  5. PTRACE_SETREGSET(NT_PRSTATUS) at the exec stop changes a register
     (r15), read back with GETREGSET. Stock FreeBSD: EINVAL (only GETREGSET
     existed; PLAN 121, same patch file). EAC uses it after its int3.
  6. GETREGSET(NT_PRFPREG) returns the 512-byte FXSAVE image (mxcsr at offset
     24 is the default 0x1f80) and SETREGSET(NT_PRFPREG) writes it back.
     Stock FreeBSD: EINVAL "not implemented" (PLAN 122, same patch file).
"""
import ctypes
import os
import signal
import sys

PTRACE_TRACEME, PTRACE_CONT, PTRACE_SYSCALL, PTRACE_SETOPTIONS = 0, 7, 24, 0x4200
PTRACE_GETSIGINFO = 0x4202
PTRACE_GETREGSET, PTRACE_SETREGSET, NT_PRSTATUS = 0x4204, 0x4205, 1
NT_PRFPREG = 2


class IOVec(ctypes.Structure):
    _fields_ = [("base", ctypes.c_void_p), ("len", ctypes.c_size_t)]


def regset(req, pid, buf, nt=NT_PRSTATUS):
    iov = IOVec(ctypes.cast(buf, ctypes.c_void_p), len(buf))
    rc = libc.ptrace(req, pid, ctypes.c_void_p(nt), ctypes.byref(iov))
    return rc, ctypes.get_errno(), iov.len
O_TRACESYSGOOD, O_TRACEEXEC = 0x1, 0x10
libc = ctypes.CDLL(None, use_errno=True)
libc.ptrace.argtypes = [ctypes.c_long, ctypes.c_long, ctypes.c_void_p, ctypes.c_void_p]
libc.ptrace.restype = ctypes.c_long
failed = 0


def report(n, ok, what):
    global failed
    print(f"{n}: {'PASS' if ok else 'FAIL'}  {what}")
    failed += 0 if ok else 1


def siginfo(pid):
    """(rc, errno, si_signo, si_code, si_pid) from PTRACE_GETSIGINFO."""
    buf = ctypes.create_string_buffer(128)
    rc = libc.ptrace(PTRACE_GETSIGINFO, pid, None, buf)
    err = ctypes.get_errno()
    i = lambda off: int.from_bytes(buf.raw[off:off + 4], "little", signed=True)
    return rc, err, i(0), i(8), i(16)


def describe(st):
    if os.WIFSTOPPED(st):
        sig = (st >> 8) & 0xff
        ev = (st >> 16) & 0xff
        return f"stopped sig {sig:#x} event {ev}"
    if os.WIFEXITED(st):
        return f"exited {os.WEXITSTATUS(st)}"
    return f"status {st:#x}"


pid = os.fork()
if pid == 0:
    libc.prctl(4, 0, 0, 0, 0)            # PR_SET_DUMPABLE 0, as EAC's helper does (PLAN 127)
    libc.ptrace(PTRACE_TRACEME, 0, None, None)
    os.kill(os.getpid(), signal.SIGSTOP)
    for _ in range(3):
        os.getppid()                     # plain syscalls the tracer may see
    os.execv("/bin/true", ["/bin/true"])
    os._exit(127)

_, st = os.waitpid(pid, 0)               # the child's SIGSTOP
# 8. Hearth PLAN 127: the child set dumpable 0 before TRACEME; Linux still
#    lets its tracer in.  Stock FreeBSD: EPERM (EAC 210 "Unexpected error #1").
rc8 = libc.ptrace(PTRACE_SETOPTIONS, pid, None, ctypes.c_void_p(O_TRACESYSGOOD | O_TRACEEXEC))
report(8, rc8 == 0, f"SETOPTIONS after the child's prctl(PR_SET_DUMPABLE, 0) + TRACEME: rc {rc8} errno {ctypes.get_errno()} (want 0)")
libc.ptrace(PTRACE_SYSCALL, pid, None, None)
_, st = os.waitpid(pid, 0)
report(1, os.WIFSTOPPED(st) and ((st >> 8) & 0xff) == (signal.SIGTRAP | 0x80),
       f"after PTRACE_SYSCALL: {describe(st)} (want sig 0x85)")
rc, err, signo, code, spid = siginfo(pid)
report(3, rc == 0 and signo == signal.SIGTRAP and code == 0x85,
       f"GETSIGINFO at syscall stop: rc {rc} errno {err} signo {signo} code {code:#x} (want 5, 0x85)")
libc.ptrace(PTRACE_CONT, pid, None, None)
_, st = os.waitpid(pid, 0)
report(2, os.WIFSTOPPED(st) and ((st >> 8) & 0xff) == signal.SIGTRAP and ((st >> 16) & 0xff) == 4,
       f"after PTRACE_CONT: {describe(st)} (want sig 0x5 event 4 = exec)")
rc, err, signo, code, spid = siginfo(pid)
report(4, rc == 0 and signo == signal.SIGTRAP and code == 0x405 and spid == pid,
       f"GETSIGINFO at exec stop: rc {rc} errno {err} signo {signo} code {code:#x} pid {spid} (want 5, 0x405, {pid})")
buf = ctypes.create_string_buffer(27 * 8)            # struct user_regs_struct
rc1, e1, _ = regset(PTRACE_GETREGSET, pid, buf)
want = 0x1122334455667788
buf.raw  # noqa
ctypes.memmove(buf, want.to_bytes(8, "little"), 8)   # r15 is the first field
rc2, e2, _ = regset(PTRACE_SETREGSET, pid, buf)
back = ctypes.create_string_buffer(27 * 8)
rc3, e3, _ = regset(PTRACE_GETREGSET, pid, back)
got = int.from_bytes(back.raw[0:8], "little")
report(5, rc1 == 0 and rc2 == 0 and rc3 == 0 and got == want,
       f"SETREGSET r15: get {rc1}/{e1} set {rc2}/{e2} reread {rc3}/{e3} r15 {got:#x} (want {want:#x})")
fp = ctypes.create_string_buffer(512)
rf, ef, lf = regset(PTRACE_GETREGSET, pid, fp, NT_PRFPREG)
mxcsr = int.from_bytes(fp.raw[24:28], "little")
rs, es, _ = regset(PTRACE_SETREGSET, pid, fp, NT_PRFPREG)
report(6, rf == 0 and lf == 512 and mxcsr == 0x1f80 and rs == 0,
       f"NT_PRFPREG: get {rf}/{ef} len {lf} mxcsr {mxcsr:#x}, set {rs}/{es} (want 0, 512, 0x1f80, 0)")
# 7. Hearth PLAN 126: SIGKILL to the stopped tracee kills it at once (Linux);
#    stock FreeBSD leaves it stopped and waitpid() hangs.  An alarm bounds it.
signal.signal(signal.SIGALRM, lambda *_: (_ for _ in ()).throw(TimeoutError()))
signal.alarm(5)
try:
    os.kill(pid, signal.SIGKILL)
    _, st = os.waitpid(pid, 0)
    signal.alarm(0)
    report(7, os.WIFSIGNALED(st) and os.WTERMSIG(st) == signal.SIGKILL,
           f"kill(SIGKILL) of the stopped tracee: {describe(st)} (want killed by 9)")
except TimeoutError:
    report(7, False, "kill(SIGKILL) of the stopped tracee: still stopped after 5 s")
    libc.ptrace(PTRACE_CONT, pid, None, None)    # let the queued SIGKILL act
    os.waitpid(pid, 0)
sys.exit(1 if failed else 0)
