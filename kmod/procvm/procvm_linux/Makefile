# procvm_linux.ko: see ../procvm_linux.c (needs linux64.ko and procvm.ko)
.PATH: ${.CURDIR}/..
SYSDIR?=	/usr/src/sys
KMOD=		procvm_linux
SRCS=		procvm_linux.c procvm.h
CFLAGS+=	-I${.CURDIR}/..

.include <bsd.kmod.mk>
