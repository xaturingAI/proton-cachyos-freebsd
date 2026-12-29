PORTNAME=	proton-cachyos
DISTVERSION=	11.0.${CACHYOS_DATE}
PORTREVISION=	67
CATEGORIES=	emulators

MAINTAINER=	180729034+xaturingAI@users.noreply.github.com
COMMENT=	CachyOS Proton (Wine fork) built natively for FreeBSD
WWW=		https://github.com/CachyOS/proton-cachyos

LICENSE=	LGPL21 LGPL3
LICENSE_COMB=	dual
LICENSE_FILE=	${WRKSRC}/LICENSE

ONLY_FOR_ARCHS=	amd64

# Pinned upstream: proton-cachyos release (Windows-side parts, launcher)
# and the matching wine-cachyos tag (built natively here).
CACHYOS_DATE=	20261204
CACHYOS_REL=	cachyos-11.0-${CACHYOS_DATE}-slr
WINE_TAG=	cachyos-11.0-${CACHYOS_DATE}-proton
RELEASE_NAME=	proton-cachyos-11.0-${CACHYOS_DATE}-slr-x86_64

MASTER_SITES=	https://github.com/CachyOS/proton-cachyos/releases/download/${CACHYOS_REL}/:release
DISTFILES=	${RELEASE_NAME}.tar.xz:release

USE_GITHUB=	nodefault
GH_TUPLE=	CachyOS:wine-cachyos:${WINE_TAG}:wine

BUILD_DEPENDS=	${LOCALBASE}/bin/flex:textproc/flex \
		patchelf:sysutils/patchelf \
		${LOCALBASE}/ffmpeg4/include/libavformat/avformat.h:multimedia/ffmpeg4 \
		${LOCALBASE}/include/linux/input.h:devel/evdev-proto

LIB_DEPENDS=	libfontconfig.so:x11-fonts/fontconfig \
		libpulse.so:audio/pulseaudio \
		libfreetype.so:print/freetype2 \
		libgnutls.so:security/gnutls \
		libvulkan.so:graphics/vulkan-loader \
		libhwloc.so:devel/hwloc2 \
		libdrm.so:graphics/libdrm \
		libdrm_amdgpu.so:graphics/libdrm \
		libwayland-client.so:graphics/wayland \
		libxkbcommon.so:x11/libxkbcommon \
		libxkbregistry.so:x11/libxkbcommon

# not LIB_DEPENDS: find-lib.sh would pick the newer ffmpeg
RUN_DEPENDS=	ffmpeg4>=0:multimedia/ffmpeg4

USES=		autoreconf bison desktop-file-utils gl gmake gnome gstreamer \
		llvm:min=17,build,noexport localbase perl5 pkgconfig \
		python shebangfix tar:xz sdl xorg
USE_CSTD=	gnu11
USE_GCC=	yes

USE_GL=		gl
USE_GNOME=	glib20
USE_GSTREAMER=	gl good libav mpeg2dec x264
USE_PERL5=	build
USE_SDL=	sdl2
USE_XORG=	x11 xext xcomposite xcursor xi xinerama xrandr xrender

WRKSRC=		${WRKDIR}/wine-cachyos-${WINE_TAG}
RELSRC=		${WRKDIR}/${RELEASE_NAME}

SHEBANG_FILES=	tools/make_requests tools/winemaker/winemaker \
		tools/winedump/function_grep.pl

# Proton dist layout: <tool>/files/{bin,lib,share}
TOOLDIR=		${PREFIX}/${PORTNAME}
GNU_CONFIGURE=		yes
GNU_CONFIGURE_PREFIX=	${TOOLDIR}/files

CONFIGURE_ARGS=	--verbose \
		--enable-archs=i386,x86_64 \
		--with-mingw CROSSCC="clang" \
		--libdir=${TOOLDIR}/files/lib \
		--disable-tests \
		--with-fontconfig \
		--with-freetype \
		--with-gnutls \
		--with-gssapi \
		--with-krb5 \
		--with-gstreamer \
		--with-hwloc \
		--with-opengl \
		--with-oss \
		--with-pthread \
		--with-pulse \
		--with-sdl \
		--with-usb \
		--with-vulkan \
		--with-wayland \
		--with-x \
		--with-xinerama \
		--with-xinput2 \
		--with-xrandr \
		--with-xrender \
		--without-alsa \
		--without-capi \
		--without-coreaudio \
		--without-cups \
		--without-dbus \
		--without-gettext \
		--without-gettextpo \
		--without-gphoto \
		--without-inotify \
		--without-netapi \
		--without-opencl \
		--without-pcap \
		--without-pcsclite \
		--without-pipewire \
		--without-sane \
		--without-udev \
		--without-unwind \
		--without-v4l2

# pulse (winepulse.drv): games use the desktop sound server (PulseAudio, or
# PipeWire's pulse server) for mixing, per-app volume and EasyEffects; with no
# reachable server winepulse reports Unavailable and Wine falls back to OSS
# (tests/audio_driver_pick.c, PLAN.md 36). pipewire stays off: the session's
# server is PulseAudio and winepipewire would come first in mmdevapi's list.
# usb (wineusb.sys), krb5/gssapi (kerberos/SSPI): libusb and MIT Kerberos
# are in FreeBSD base, so these cost no extra packages (PLAN.md item 17).
# FreeBSD's base libusb is -lusb (pkg-config says so) and has
# libusb_interrupt_event_handler, but configure links a test with the Linux
# name -lusb-1.0; give it the answer.
CONFIGURE_ENV=	CPPBIN="false" CPPFLAGS="" FLEX="${LOCALBASE}/bin/flex" \
		ac_cv_lib_usb_1_0_libusb_interrupt_event_handler=yes \
		JXRLIB_CFLAGS="-I${LOCALBASE}/include/jxrlib" \
		PKG_CONFIG_PATH="${LOCALBASE}/ffmpeg4/libdata/pkgconfig"

# ntsync: always compiled in (files/patch-*ntsync__tmp.h); used at run
# time only when the kmod/ntsync kernel module provides /dev/ntsync.
CFLAGS+=	-D__NR_futex="-1" -Werror=implicit-function-declaration -Wno-int-conversion
# GNU hash tables in Wine's unix libraries and loader, as Linux builds have:
# EAC's Linux module looks up exported symbols itself (GNU hash only, like
# glibc-era code), and the port's linker wrote only DT_HASH (PLAN 77).
LDFLAGS+=	-Wl,--hash-style=both
CFLAGS_i386+=	-mpreferred-stack-boundary=4 -mstackrealign
PIE_UNSAFE=	yes

CONFLICTS_INSTALL=	none

BINARY_ALIAS+=	clang=${LOCALBASE}/bin/clang${LLVM_VERSION} \
		lld-link=${LOCALBASE}/bin/lld-link${LLVM_VERSION}

PLIST_FILES=	bin/proton-cachyos-run

SUB_FILES=	freebsd-run.sh proton-cachyos-run pkg-message run.sh
SUB_LIST=	TOOLDIR=${TOOLDIR} RELEASE=${CACHYOS_REL}

.include <bsd.port.pre.mk>

CONFIGURE_ARGS+=	--enable-win64

post-patch:
.for p in proton utilities.py protonfixes_checks.py
	@${ECHO_MSG} "===>  Applying FreeBSD launcher patch ${p}"
	@cd ${RELSRC} && ${PATCH} -s -p0 < ${FILESDIR}/proton/patch-${p}
.endfor
	@${ECHO_MSG} "===>  Applying GE-Proton patches (files/ge/README.md)"
	@# -V none: no .orig backups.  FreeBSD patch saves one by default, and a GE
	@# patch applied with fuzz overwrote our pristine .orig files, so
	@# `make makepatch` then baked GE hunks into our patches (PLAN 93).
	@cd ${WRKSRC} && for p in ${FILESDIR}/ge/[0-9]*.patch; do \
		${PATCH} -s -p1 -N -V none < $$p || { ${ECHO_MSG} "GE patch failed: $$p"; exit 1; }; done

pre-configure:
	cd ${WRKSRC} && ${SETENV} ${MAKE_ENV} ${PYTHON_CMD} \
		dlls/winevulkan/make_vulkan --xml vk.xml --video-xml video.xml
	cd ${WRKSRC} && ${PERL5} tools/make_specfiles

pre-build:
	cd ${WRKSRC} && ${MAKE_CMD} depend
	cd ${WRKSRC} && ${PERL5} tools/make_requests

# Stand-in "libc.so" whose dlopen/dlsym EAC's Wine module loader calls
# (see files/eac-libc.c). Built natively; loaded by ntdll when
# WINE_HACK_NATIVE_SYSCALLS=1.
post-build:
	@${MKDIR} ${WRKDIR}/eac-glibc
	${CC} ${CFLAGS} -fPIC -shared -fvisibility=hidden -Wl,--hash-style=both \
		-Wl,--version-script=${FILESDIR}/eac-libc.map \
		-o ${WRKDIR}/eac-glibc/libc.so.6 ${FILESDIR}/eac-libc.c
	${CC} ${CFLAGS} -fPIC -shared -Wl,--hash-style=both \
		-Wl,--version-script=${FILESDIR}/eac-netfix.map \
		-o ${WRKDIR}/eac-glibc/libeac-netfix.so ${FILESDIR}/eac-netfix.c
# Private dynamic linker for the wine loader (Hearth rtld/, PLAN 78):
# FreeBSD's rtld giving Wine's objects glibc-style .dynamic pointers before
# r_debug_state reports them (EAC's Linux module reads them from its hook).
# Built from FREEBSD_SRC (a git checkout of the running release); without
# it the loader keeps /libexec/ld-elf.so.1.
	@if env FREEBSD_SRC=${FREEBSD_SRC:U${HOME}/src/freebsd-src} RTLD_WORK=${WRKDIR}/rtld-build \
	    ${SH} ${.CURDIR}/../../rtld/build.sh ${WRKDIR}/ld-elf.so.1; then :; else \
		${ECHO_MSG} "===> private rtld not built (see the messages above; FREEBSD_SRC=${FREEBSD_SRC:U${HOME}/src/freebsd-src}): wine uses /libexec/ld-elf.so.1"; \
		${RM} -f ${WRKDIR}/ld-elf.so.1; fi

post-install:
	@if [ -f ${WRKDIR}/ld-elf.so.1 ]; then \
		${MKDIR} ${STAGEDIR}${TOOLDIR}/files/libexec; \
		${INSTALL_PROGRAM} ${WRKDIR}/ld-elf.so.1 ${STAGEDIR}${TOOLDIR}/files/libexec/ld-elf.so.1; \
		for f in bin/wine lib/wine/x86_64-unix/wine; do \
			patchelf --set-interpreter ${TOOLDIR}/files/libexec/ld-elf.so.1 \
			    ${STAGEDIR}${TOOLDIR}/files/$$f; done; \
		${ECHO_MSG} "===> wine loaders use the private rtld ${TOOLDIR}/files/libexec/ld-elf.so.1"; fi
	${ELFCTL} -e +noaslr ${STAGEDIR}${TOOLDIR}/files/bin/wine
	${RM} -r ${STAGEDIR}${TOOLDIR}/files/include ${STAGEDIR}${PREFIX}/share/man \
		${STAGEDIR}${TOOLDIR}/files/share/applications
	${SH} ${FILESDIR}/install-release.sh ${RELSRC} ${STAGEDIR}${TOOLDIR}
	${INSTALL_DATA} ${FILESDIR}/compatibilitytool.vdf ${FILESDIR}/toolmanifest.vdf \
		${STAGEDIR}${TOOLDIR}/
	${INSTALL_SCRIPT} ${WRKDIR}/run.sh ${WRKDIR}/freebsd-run.sh ${STAGEDIR}${TOOLDIR}/
	${INSTALL_SCRIPT} ${WRKDIR}/proton-cachyos-run ${STAGEDIR}${PREFIX}/bin/
	@${MKDIR} ${STAGEDIR}${TOOLDIR}/files/lib/wine/x86_64-unix/eac-glibc
	${INSTALL_LIB} ${WRKDIR}/eac-glibc/libc.so.6 ${WRKDIR}/eac-glibc/libeac-netfix.so \
		${STAGEDIR}${TOOLDIR}/files/lib/wine/x86_64-unix/eac-glibc/
	@cd ${STAGEDIR}${PREFIX} && ${FIND} ${PORTNAME} \( -type f -o -type l \) | \
		${SORT} >> ${TMPPLIST}
# Empty folders of the prefix template (see install-release.sh) are only
# packaged when listed with @dir.
	@cd ${STAGEDIR}${PREFIX} && ${FIND} ${PORTNAME} -type d -empty | \
		${SORT} | ${SED} -e 's|^|@dir |' >> ${TMPPLIST}

.include <bsd.port.post.mk>
