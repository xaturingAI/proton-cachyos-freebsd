Make Wine's bundled ntsync header build on FreeBSD, so the in-kernel
sync path is compiled in and used when /dev/ntsync (kmod/ntsync) exists.

--- dlls/ntdll/unix/ntsync_tmp.h.orig	2026-10-20 11:07:14 UTC
+++ dlls/ntdll/unix/ntsync_tmp.h
@@ -8,7 +8,16 @@
 #ifndef __LINUX_NTSYNC_H
 #define __LINUX_NTSYNC_H
 
+#ifdef __linux__
 #include <linux/types.h>
+#else
+/* FreeBSD: same ABI, provided by the ntsync.ko kernel module (kmod/ntsync).
+ * Only the Linux fixed-size type names are missing here. */
+#include <stdint.h>
+#include <sys/ioccom.h>
+typedef uint32_t __u32;
+typedef uint64_t __u64;
+#endif
 
 struct ntsync_sem_args {
 	__u32 count;
