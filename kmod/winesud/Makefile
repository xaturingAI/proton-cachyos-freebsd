# Build the winesud kernel module (Wine syscall user dispatch).
#
#   make SYSDIR=$HOME/src/freebsd-src/sys     # kernel sources (default /usr/src/sys)
#   sudo make SYSDIR=... install               # copies winesud.ko to /boot/modules
#   sudo kldload winesud                       # creates /dev/winesud
#
# bsd.kmod.mk does all the work: it compiles SRCS with the kernel's flags
# and links them into ${KMOD}.ko.
SYSDIR?=	/usr/src/sys
KMOD=		winesud
SRCS=		winesud.c winesud.h

.include <bsd.kmod.mk>
