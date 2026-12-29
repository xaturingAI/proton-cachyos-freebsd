# procvm.ko: see ../procvm.c
.PATH: ${.CURDIR}/..
SYSDIR?=	/usr/src/sys
KMOD=		procvm
SRCS=		procvm.c procvm.h
CFLAGS+=	-I${.CURDIR}/..

.include <bsd.kmod.mk>
