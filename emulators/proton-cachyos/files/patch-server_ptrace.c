--- server/ptrace.c.orig	2026-12-13 22:41:15 UTC
+++ server/ptrace.c
@@ -370,6 +370,114 @@ static int read_process_memory_vm( struct thread *thre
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
+/* procvm.ko (Hearth kmod/procvm, PLAN 82): process_vm_readv/writev as
+ * native syscalls with dynamic numbers, found by module name.  Same checks
+ * as /proc/<pid>/mem, but one syscall per access instead of open + pread +
+ * close.  Returns the syscall number, or -1 when the module is not loaded
+ * (then the procfs path below is used).  Looked up again after a failure,
+ * so loading the module while wineserver runs takes effect. */
+#include <sys/param.h>
+#include <sys/module.h>
+#include <sys/syscall.h>
+#include <sys/uio.h>
+static int procvm_nr[2] = { -1, -1 };
+
+static int procvm_lookup( int write )
+{
+    if (procvm_nr[write] == -1)
+    {
+        struct module_stat ms;
+        int id = modfind( write ? "sys/procvm_writev" : "sys/procvm_readv" );
+        memset( &ms, 0, sizeof(ms) );
+        ms.version = sizeof(ms);
+        if (id != -1 && !modstat( id, &ms ))
+        {
+            /* If the module is unloaded later, its old syscall number is
+             * unused and the kernel would send SIGSYS, killing wineserver
+             * and every Wine process; ignored, the call returns ENOSYS and
+             * we fall back below.  wineserver does not use SIGSYS itself. */
+            signal( SIGSYS, SIG_IGN );
+            procvm_nr[write] = ms.data.intval;
+        }
+    }
+    return procvm_nr[write];
+}
+
+/* one procvm copy; -2 when procvm is unavailable (fall back), else bytes or -1 */
+static ssize_t procvm_copy( int write, pid_t pid, void *local, client_ptr_t remote, data_size_t size )
+{
+    struct iovec l = { local, size }, r = { (void *)(ULONG_PTR)remote, size };
+    int nr = procvm_lookup( write );
+    ssize_t len;
+
+    if (nr == -1) return -2;
+    /* syscall() is variadic: counts and flags are unsigned long in the
+     * kernel's view; plain int literals leave the upper half of their
+     * registers undefined (the kernel then saw a huge count: EINVAL) */
+    len = syscall( nr, pid, &l, (unsigned long)1, &r, (unsigned long)1, (unsigned long)0 );
+    if (len == -1 && errno == ENOSYS)        /* module unloaded: look it up again next time */
+    {
+        procvm_nr[write] = -1;
+        return -2;
+    }
+    return len;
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
+    if ((len = procvm_copy( 0, thread->unix_pid, dest, ptr, size )) != -2)
+    {
+        if (len == size) return 1;
+        set_error( STATUS_PARTIAL_COPY );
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
@@ -403,6 +511,29 @@ static int write_process_memory_vm( struct thread *thr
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
+    if ((len = procvm_copy( 1, thread->unix_pid, (void *)src, ptr, size )) == -2)
+    {
+        if ((fd = open_process_mem( thread, O_WRONLY )) == -1) return -1;
+        len = pwrite( fd, src, size, (off_t)ptr );
+        close( fd );
+    }
+    if (written) *written = len > 0 ? len : 0;
     if (len != size) set_error( STATUS_PARTIAL_COPY );
     return len == size;
 }
