--- dlls/ntdll/unix/env.c.orig	2026-12-13 22:41:15 UTC
+++ dlls/ntdll/unix/env.c
@@ -41,6 +41,11 @@
 #ifdef HAVE_PWD_H
 # include <pwd.h>
 #endif
+#ifdef __FreeBSD__
+# include <pthread.h>
+# include <pthread_np.h>
+# include <sys/sysctl.h>
+#endif
 #ifdef __APPLE__
 # include <CoreFoundation/CFLocale.h>
 # include <CoreFoundation/CFString.h>
@@ -504,9 +509,44 @@ static void set_process_name( const char *name )
 #endif
     prctl( PR_SET_NAME, name );
 #endif
+#ifdef __FreeBSD__
+    /* PLAN 109: what Linux's prctl(PR_SET_NAME) above does.  Linux's
+     * /proc/<pid>/comm and the Name: line of /proc/<pid>/status are the main
+     * thread's name, so a Wine process reads as "nightreign.exe" there; the
+     * kernel's p_comm here stays "wine" (nothing renames a process after
+     * exec), but the main thread's name can be set, and our Linux /proc fakes
+     * (ntdll, EAC stand-in) report it.  Can go upstream with the fakes. */
+    pthread_set_name_np( pthread_self(), name );
+#endif
 }
 
+#ifdef __FreeBSD__
+/* PLAN 109: Linux's /proc/<pid>/cmdline of a Wine process is the rebuilt
+ * argv (Windows exe path, then its arguments, each NUL-terminated), because
+ * rebuild_argv shifts the strings in place there.  setproctitle() keeps only
+ * one string, so HELLDIVERS 2 read as "...helldivers2.exe" without
+ * "--bundle-dir data --release".  The kernel stores whatever bytes the
+ * process gives kern.proc.args.<pid> (setproctitle uses the same sysctl), so
+ * hand it the NUL-separated list.  Over kern.ps_arg_cache_limit (256 bytes
+ * by default) the sysctl fails and setproctitle's title stays. */
+static void set_process_args(void)
+{
+    char buf[1024];
+    size_t len = 0, n;
+    int i, mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ARGS, getpid() };
 
+    for (i = 0; i < main_argc; i++)
+    {
+        n = strlen( main_argv[i] ) + 1;
+        if (len + n > sizeof(buf)) return;
+        memcpy( buf + len, main_argv[i], n );
+        len += n;
+    }
+    if (len) sysctl( mib, 4, NULL, NULL, buf, len );
+}
+#endif
+
+
 /***********************************************************************
  *           rebuild_argv
  *
@@ -534,6 +574,9 @@ static void rebuild_argv(void)
 
     main_argv[--main_argc] = NULL;
     set_process_name( main_argv[0] );
+#ifdef __FreeBSD__
+    set_process_args();                                    /* PLAN 109: after setproctitle */
+#endif
 }
 
 
