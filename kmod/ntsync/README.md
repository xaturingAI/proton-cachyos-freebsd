# ntsync.ko: Windows sync objects in the FreeBSD kernel, for Wine

Gives FreeBSD the same `/dev/ntsync` device that Linux has, so Wine/Proton can
do Windows waits (events, mutexes, semaphores, WaitForMultipleObjects) in the
kernel instead of asking wineserver over a socket for each one.

## Files

| File | What it is |
|---|---|
| `ntsync.c` | The whole driver. Start with the "READ THIS FIRST" comment at the top: it explains the objects, the call flow and the locking rule. Every function says what it does and who calls it. |
| `ntsync.h` | The ioctl interface. Must stay identical to Wine's `ntsync_tmp.h`. |
| `Makefile` | Standard `bsd.kmod.mk` module build. |
| `tests/ntsync_test.c` | Userland tests that make the same calls Wine makes. |

## Build, load, test

    make SYSDIR=$HOME/src/freebsd-src/sys     # kernel source must match the running kernel
    sudo kldload ./ntsync.ko                   # creates /dev/ntsync
    cd tests && cc -Wall -I.. -o ntsync_test ntsync_test.c -lpthread && ./ntsync_test
    sudo kldunload ntsync                      # refused (EBUSY) while anything uses it

Install permanently:

    sudo make SYSDIR=$HOME/src/freebsd-src/sys install   # -> /boot/modules/ntsync.ko
    sudo sysrc kld_list+="ntsync"

## Using it with Proton

Wine has to be built with ntsync support (the port's
`files/patch-*ntsync__tmp.h` patches do this). With the module loaded, the
first line wineserver prints is `ntsync: up and running.`; without it,
`wineserver: using server-side synchronization.`. To turn it off for one
game, use `PROTON_NO_NTSYNC=1 %command%`.

## Differences from Linux (all on purpose)

- One lock per device instead of per-object locks: simpler, still far
  cheaper than a wineserver round trip.
- A `NTSYNC_WAIT_REALTIME` timeout is converted to the monotonic clock once
  at the start of the wait, so changing the wall clock during a wait is not
  noticed.
- On `EOWNERDEAD`, FreeBSD's ioctl layer would not copy `index` back, so the
  driver writes that one field to userland itself.
