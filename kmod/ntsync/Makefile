# Build the ntsync kernel module.
#
#   make SYSDIR=$HOME/src/freebsd-src/sys     # kernel sources (default /usr/src/sys)
#   sudo make install                          # copies ntsync.ko to /boot/modules
#   sudo kldload ntsync                        # creates /dev/ntsync
#
# bsd.kmod.mk does all the work: it compiles SRCS with the kernel's flags
# and links them into ${KMOD}.ko.
SYSDIR?=	/usr/src/sys
KMOD=		ntsync
SRCS=		ntsync.c ntsync.h

.include <bsd.kmod.mk>
