PORTNAME=	fossilize
DISTVERSION=	g20261210
CATEGORIES=	graphics

MAINTAINER=	ports@FreeBSD.org
COMMENT=	Vulkan pipeline recorder and replayer (shader pre-caching)
WWW=		https://github.com/ValveSoftware/Fossilize

LICENSE=	MIT
LICENSE_FILE=	${WRKSRC}/LICENSE

# Built with the system SPIR-V Tools (the bundled submodule is skipped).
LIB_DEPENDS=	libepoll-shim.so:devel/libepoll-shim \
		libSPIRV-Tools-shared.so:graphics/spirv-tools \
		libvulkan.so:graphics/vulkan-loader
BUILD_DEPENDS=	vulkan-headers>0:graphics/vulkan-headers

USES=		cmake compiler:c++17-lang pkgconfig
USE_GITHUB=	yes
GH_ACCOUNT=	ValveSoftware
GH_PROJECT=	Fossilize
GH_TAGNAME=	556da9ff7d7616704dda515756219ab1dab693ec
GH_TUPLE=	miloyip:rapidjson:8f4c021fa2f1e001d2376095928fc0532adf2ae6:rapidjson/rapidjson \
		zeux:volk:8a2387afabdf1336f132e0a8bf38701df9838130:volk/cli/volk \
		KhronosGroup:SPIRV-Headers:496543121ce6419f23d6fa5d7194ba66c36212d2:spirvheaders/cli/SPIRV-Headers \
		KhronosGroup:SPIRV-Cross:a0fba56c34a6700f1724bf9b751da5b488a3775c:spirvcross/cli/SPIRV-Cross

# FreeBSD support: _umtx_op futex, procctl, kinfo_proc, KERN_PROC_PATHNAME,
# libepoll-shim, system SPIR-V Tools. See files/extra-patch-freebsd.
EXTRA_PATCHES=	${FILESDIR}/extra-patch-freebsd:-p1

CMAKE_OFF=	FOSSILIZE_TESTS
CMAKE_ON=	FOSSILIZE_CLI FOSSILIZE_VULKAN_LAYER

.include <bsd.port.mk>
