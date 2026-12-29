# Build procvm.ko (native process_vm_readv/writev syscalls) and
# procvm_linux.ko (the same calls in the Linuxulator).  PLAN 82.
#
#   make SYSDIR=$HOME/src/freebsd-src/sys     # kernel sources (default /usr/src/sys)
#   sudo make SYSDIR=... install               # copies both .ko to /boot/modules
#   sudo kldload procvm                        # native syscalls (wineserver)
#   sudo kldload procvm_linux                  # Linuxulator 310/311 (needs linux64)
#
# Two modules so that loading procvm never pulls in the Linuxulator.
SYSDIR?=	/usr/src/sys
SUBDIR=		procvm procvm_linux

.include <bsd.subdir.mk>
