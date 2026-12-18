--- server/ptrace.c.orig	2026-12-07 23:52:33 UTC
+++ server/ptrace.c
@@ -370,6 +370,55 @@ static int read_process_memory_vm( struct thread *thre
     set_error( STATUS_PARTIAL_COPY );
     return 0;
 }
+#elif defined(__FreeBSD__)
+/* FreeBSD has no process_vm_readv/writev.  Without this, every cross-process
+ * NtRead/WriteVirtualMemory falls back to PT_ATTACH, which stops *every*
+ * thread of the target (Linux ptrace stops one thread), then moves one long
+ * per syscall: anti-cheat that polls another process froze Farlight 84 ~30%
+ * of the time.  procfs/linprocfs "mem" goes through proc_rwmem(), which works
+ * on a running process with the same p_candebug() check as ptrace. */
+static const char *procfs_mem_format(void)
+{
+    static const char *format;
+    static int checked;
+
+    if (!checked)
+    {
+        checked = 1;
+        if (!access( "/proc/curproc/mem", F_OK )) format = "/proc/%d/mem";
+        else if (!access( "/compat/linux/proc/self/mem", F_OK )) format = "/compat/linux/proc/%d/mem";
+    }
+    return format;
+}
+
+/* returns an fd on the target's mem file, or -1 to fall back to ptrace */
+static int open_process_mem( struct thread *thread, int flags )
+{
+    const char *format = procfs_mem_format();
+    char path[48];
+
+    if (!format) return -1;
+    snprintf( path, sizeof(path), format, thread->unix_pid );
+    return open( path, flags | O_CLOEXEC );
+}
+
+static int read_process_memory_vm( struct thread *thread, client_ptr_t ptr, data_size_t size, char *dest )
+{
+    ssize_t len;
+    int fd;
+
+    if (thread->unix_pid == -1 || !is_process_init_done( thread->process ))
+    {
+        set_error( STATUS_ACCESS_DENIED );
+        return 0;
+    }
+    if ((fd = open_process_mem( thread, O_RDONLY )) == -1) return -1;
+    len = pread( fd, dest, size, (off_t)ptr );
+    close( fd );
+    if (len == size) return 1;
+    set_error( STATUS_PARTIAL_COPY );
+    return 0;
+}
 #else
 static int read_process_memory_vm( struct thread *thread, client_ptr_t ptr, data_size_t size, char *dest )
 {
@@ -403,6 +452,26 @@ static int write_process_memory_vm( struct thread *thr
     }
 
     if (written) *written = max( len, 0 );
+    if (len != size) set_error( STATUS_PARTIAL_COPY );
+    return len == size;
+}
+#elif defined(__FreeBSD__)
+/* see read_process_memory_vm above: write without stopping the target */
+static int write_process_memory_vm( struct thread *thread, client_ptr_t ptr, data_size_t size, const char *src,
+                                    data_size_t *written )
+{
+    ssize_t len;
+    int fd;
+
+    if (thread->unix_pid == -1 || !is_process_init_done( thread->process ))
+    {
+        set_error( STATUS_ACCESS_DENIED );
+        return 0;
+    }
+    if ((fd = open_process_mem( thread, O_WRONLY )) == -1) return -1;
+    len = pwrite( fd, src, size, (off_t)ptr );
+    close( fd );
+    if (written) *written = len > 0 ? len : 0;
     if (len != size) set_error( STATUS_PARTIAL_COPY );
     return len == size;
 }
