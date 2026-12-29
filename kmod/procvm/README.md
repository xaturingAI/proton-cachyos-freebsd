# procvm: process_vm_readv / process_vm_writev for FreeBSD

Two kernel modules (PLAN 82):

| Module | What it adds | Used by |
|---|---|---|
| `procvm.ko` | native syscalls `procvm_readv` / `procvm_writev` (dynamic numbers, Linux's arguments) | our wineserver (`server/ptrace.c` patch): NtReadVirtualMemory / NtWriteVirtualMemory of other Wine processes |
| `procvm_linux.ko` | the Linuxulator's `process_vm_readv` (310) / `process_vm_writev` (311), which are "not implemented" stubs in linux64.ko | Linux programs under the Linuxulator (EAC's Linux helper, Linux Wine, debuggers) |

Both copy with `proc_rwmem()` on a held process with `PRVM_CHECK_DEBUG |
PRVM_BLOCK_EXEC`, exactly what `/proc/<pid>/mem` does: the caller must be
allowed to debug the target (same uid, not setuid, or root). The target
keeps running (ptrace would stop it). Linux semantics: remote ranges are
copied in order through the local buffers; the result is the byte count; a
copy stops at the first inaccessible remote range (partial count, or EFAULT
if nothing was copied); flags must be 0; at most 1024 iovecs per side.

wineserver finds the syscalls by module name (`modfind("sys/procvm_readv")`
+ `modstat()`); without the module it keeps using `/proc/<pid>/mem`
(open + pread + close per access). It ignores SIGSYS once it uses procvm, so
unloading the module while Wine runs only makes it fall back.

## Build, install, test

    cd kmod/procvm
    make SYSDIR=$HOME/src/freebsd-src/sys
    sudo make SYSDIR=$HOME/src/freebsd-src/sys install   # /boot/modules
    sudo kldload procvm            # native syscalls
    sudo kldload procvm_linux      # Linuxulator 310/311 (needs linux64)
    cc -o tests/procvm_test tests/procvm_test.c && tests/procvm_test

To load at boot: `procvm_load="YES"` and `procvm_linux_load="YES"` in
`/boot/loader.conf`.
