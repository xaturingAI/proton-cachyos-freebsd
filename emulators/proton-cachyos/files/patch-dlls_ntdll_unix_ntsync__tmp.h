--- dlls/ntdll/unix/ntsync_tmp.h.orig	2026-12-13 22:41:15 UTC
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
