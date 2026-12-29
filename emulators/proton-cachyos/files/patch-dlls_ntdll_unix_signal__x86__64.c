--- dlls/ntdll/unix/signal_x86_64.c.orig	2026-12-13 22:41:15 UTC
+++ dlls/ntdll/unix/signal_x86_64.c
@@ -208,8 +208,35 @@ __ASM_GLOBAL_FUNC( modify_ldt,
 
 #elif defined(__FreeBSD__) || defined (__FreeBSD_kernel__)
 
+#include <machine/segments.h>
 #include <machine/trap.h>
+#include <sys/ioctl.h>
+#include <fcntl.h>
+#include <string.h>
 
+/* FreeBSD has no Syscall User Dispatch.  The winesud kernel module
+ * (/dev/winesud) provides the same service: while a thread's selector byte
+ * says BLOCK, a `syscall` instruction executed outside the registered
+ * ranges is not run; the thread gets SIGSYS with si_code WINESUD_SI_CODE
+ * and all registers unchanged.  These definitions must match the module's
+ * winesud.h exactly. */
+#define WINESUD_MAX_RANGES     8
+#define WINESUD_SELECTOR_ALLOW 0
+#define WINESUD_SELECTOR_BLOCK 1
+#define WINESUD_SI_CODE        2
+struct winesud_range { uint64_t start; uint64_t len; };
+struct winesud_args
+{
+    uint64_t selector;
+    uint32_t nranges;
+    uint32_t flags;
+    struct winesud_range ranges[WINESUD_MAX_RANGES];
+};
+#define WINESUD_IOC_ON  _IOW('W', 1, struct winesud_args)
+#define WINESUD_IOC_OFF _IO('W', 2)
+
+static int winesud_fd = -1;  /* open /dev/winesud, or -1 if unavailable */
+
 #define RAX_sig(context)     ((context)->uc_mcontext.mc_rax)
 #define RBX_sig(context)     ((context)->uc_mcontext.mc_rbx)
 #define RCX_sig(context)     ((context)->uc_mcontext.mc_rcx)
@@ -933,6 +960,12 @@ static inline ucontext_t *init_handler( void *sigconte
         if (fs32_sel && !((struct ntdll_thread_data *)&teb->GdiTebBatch)->system_thread)
             arch_prctl( ARCH_SET_FS, thread_data->pthread_teb );
     }
+#elif defined(__FreeBSD__)
+    if (syscall_dispatch_enabled)
+    {
+        struct amd64_thread_data *thread_data = (struct amd64_thread_data *)&NtCurrentTeb()->GdiTebBatch;
+        thread_data->syscall_dispatch = WINESUD_SELECTOR_ALLOW;
+    }
 #elif defined __APPLE__
     {
         struct amd64_thread_data *thread_data = (struct amd64_thread_data *)&get_current_teb()->GdiTebBatch;
@@ -966,6 +999,13 @@ static inline void leave_handler( ucontext_t *sigconte
         thread_data->syscall_dispatch = 1;  /* SYSCALL_DISPATCH_FILTER_BLOCK */
         if (fs32_sel) __asm__ volatile( "movw %0,%%fs" :: "r" (fs32_sel) );
     }
+#elif defined(__FreeBSD__)
+    struct amd64_thread_data *thread_data = (struct amd64_thread_data *)&NtCurrentTeb()->GdiTebBatch;
+    if (syscall_dispatch_enabled &&
+        !((struct ntdll_thread_data *)thread_data)->system_thread &&
+        !is_inside_signal_stack( (void *)RSP_sig(sigcontext )) &&
+        !is_inside_syscall( RSP_sig(sigcontext) ))
+        thread_data->syscall_dispatch = WINESUD_SELECTOR_BLOCK;
 #elif defined __APPLE__
     if (!is_inside_signal_stack( (void *)RSP_sig(sigcontext )) &&
         !is_inside_syscall( RSP_sig(sigcontext )))
@@ -1849,6 +1889,13 @@ __ASM_GLOBAL_FUNC( call_user_mode_callback,
                    "jz 1f\n\t"
                    "movw %ax,%fs\n"
                    "1:\n\t"
+#elif defined(__FreeBSD__)
+                   "movb $1,0x340(%r13)\n\t"   /* amd64_thread_data()->syscall_dispatch */
+                   "movw 0x338(%r13),%ax\n"    /* amd64_thread_data()->fs */
+                   "testw %ax,%ax\n\t"
+                   "jz 1f\n\t"
+                   "movw %ax,%fs\n"
+                   "1:\n\t"
 #elif defined __APPLE__
                    "movq %rcx,%r10\n\t"
                    "movq %r13,%rdi\n\t"
@@ -2554,6 +2601,51 @@ static inline BOOL check_invalid_gsbase( ucontext_t *u
 }
 
 
+#ifdef __FreeBSD__
+#include <sys/thr.h>
+#include <sys/linker.h>
+/***********************************************************************
+ *           foreign_thread_signal
+ *
+ * A hardware signal on a thread Wine did not create (PLAN 71).  Wine keeps
+ * the TEB in GSBASE; threads started by EAC's Linux module or by NVIDIA's
+ * driver (VK_NV_low_latency2 "vkLowLatencySleepTiming", PLAN 66) have
+ * GSBASE 0.  init_handler()/save_context() would read the TEB through it
+ * and fault inside the handler, so the core showed segv_handler instead of
+ * the real fault.  No Windows exception can be raised there (no TEB, no SEH
+ * chain): log the fault, give the signal its default action and return,
+ * so the faulting instruction runs again and the kernel ends the process
+ * with a core at the real place.  SIGTRAP is only logged.
+ * Returns TRUE when the signal was a foreign thread's.
+ */
+static BOOL foreign_thread_signal( int signal, siginfo_t *siginfo, void *sigcontext )
+{
+    ucontext_t *uc = sigcontext;
+    void *gs = NULL;
+    char buf[320];
+    long tid = 0;
+    int n;
+
+    amd64_get_gsbase( &gs );
+    if (gs) return FALSE;
+    thr_self( &tid );
+    n = snprintf( buf, sizeof(buf),
+                  "wine: signal %d (code %d) on thread %ld that Wine did not create: rip %p, address %p%s\n",
+                  signal, siginfo->si_code, tid, (void *)RIP_sig(uc), siginfo->si_addr,
+                  signal == SIGTRAP ? "; ignored" : "; no Windows exception possible, default action (core at the real fault)" );
+    if (n > 0) write( 2, buf, min( n, (int)sizeof(buf) - 1 ) );
+    if (signal != SIGTRAP)
+    {
+        struct sigaction dfl;
+        memset( &dfl, 0, sizeof(dfl) );
+        dfl.sa_handler = SIG_DFL;
+        syscall( SYS_sigaction, signal, &dfl, NULL );   /* the kernel's table, as for SIGSYS */
+    }
+    return TRUE;
+}
+#endif
+
+
 /**********************************************************************
  *		segv_handler
  *
@@ -2573,6 +2665,9 @@ static void segv_handler( int signal, siginfo_t *sigin
                                (ULONG_PTR *)&RDX_sig(ucontext) ))
         return;
 
+#ifdef __FreeBSD__
+    if (foreign_thread_signal( signal, siginfo, sigcontext )) return;
+#endif
     init_handler( sigcontext );
     rec.ExceptionAddress = (void *)RIP_sig(ucontext);
     save_context( &context, ucontext );
@@ -2659,6 +2754,31 @@ static void segv_handler( int signal, siginfo_t *sigin
 }
 
 
+/* Check whether a SIGTRAP was sent for an int3 instruction. The kernel sends those with
+ * SI_KERNEL, single-step and hardware breakpoint traps have their own codes. The trap number
+ * in the signal context is normally 3 for them, but not always: in a process that maps a file
+ * with uprobes, like the host libc under an eBPF monitor, the kernel first takes every int3 for
+ * a possible uprobe and then sends the SIGTRAP without setting the trap number, which is left
+ * at that of the thread's previous trap. Only then look at the instruction, and read it under
+ * the virtual lock: another thread may have made the page inaccessible since the int3 ran. */
+static BOOL is_int3_trap( const siginfo_t *siginfo, ucontext_t *ucontext )
+{
+#ifdef SI_KERNEL
+    const BYTE *ip = (const BYTE *)RIP_sig(ucontext);
+    BYTE instr[2];
+
+    if (siginfo->si_code != SI_KERNEL) return FALSE;
+    if (TRAP_sig(ucontext) == TRAP_x86_BPTFLT) return TRUE;
+    if (virtual_uninterrupted_read_memory( ip - 1, &instr[1], 1 ) != 1) return FALSE;
+    if (instr[1] == 0xcc) return TRUE;
+    return instr[1] == 0x03 && virtual_uninterrupted_read_memory( ip - 2, &instr[0], 1 ) == 1 &&
+           instr[0] == 0xcd;
+#else
+    return FALSE;
+#endif
+}
+
+
 /**********************************************************************
  *		trap_handler
  *
@@ -2666,16 +2786,40 @@ static void trap_handler( int signal, siginfo_t *sigin
  */
 static void trap_handler( int signal, siginfo_t *siginfo, void *sigcontext )
 {
-    ucontext_t *ucontext = init_handler( sigcontext );
+    ucontext_t *ucontext;
     EXCEPTION_RECORD rec = { 0 };
     struct xcontext context;
 
+#ifdef __FreeBSD__
+    if (foreign_thread_signal( signal, siginfo, sigcontext )) return;
+#endif
+    ucontext = init_handler( sigcontext );
+
+#ifdef __FreeBSD__
+    /* FreeBSD's amd64_syscall() posts a TRAP_TRACE SIGTRAP after every
+     * syscall made with the trap flag set, even when winesud turned that
+     * syscall into a SIGSYS.  The SIGSYS frame is already built by then, so
+     * this SIGTRAP arrives with rip at the signal trampoline (FreeBSD's
+     * sigcode starts with "call *(%rsp)", ff 14 24) before the SIGSYS
+     * handler has run.  Linux sends no such trap: the real single step comes
+     * after the SIGSYS handler returns and sigreturn restores TF.  EAC tests
+     * this (raw invalid syscall with TF set).  Ignore the extra trap. */
+    if (siginfo->si_code == TRAP_TRACE && siginfo->si_addr == (void *)RIP_sig(ucontext))
+    {
+        const unsigned char *pc = (const unsigned char *)RIP_sig(ucontext);
+        if (pc[0] == 0xff && pc[1] == 0x14 && pc[2] == 0x24)
+        {
+            TRACE_(seh)( "ignoring FreeBSD post-syscall trace trap at sigcode %p\n", pc );
+            return;
+        }
+    }
+#endif
     if (handle_syscall_trap( ucontext, siginfo )) return;
 
     rec.ExceptionAddress = (void *)RIP_sig(ucontext);
     save_context( &context, ucontext );
 
-    switch (TRAP_sig(ucontext))
+    switch (is_int3_trap( siginfo, ucontext ) ? TRAP_x86_BPTFLT : TRAP_sig(ucontext))
     {
     case TRAP_x86_TRCTRAP:
         rec.ExceptionCode = EXCEPTION_SINGLE_STEP;
@@ -2700,10 +2844,15 @@ static void fpe_handler( int signal, siginfo_t *siginf
  */
 static void fpe_handler( int signal, siginfo_t *siginfo, void *sigcontext )
 {
-    ucontext_t *ucontext = init_handler( sigcontext );
-    EXCEPTION_RECORD rec = { .ExceptionAddress = (void *)RIP_sig(ucontext) };
+    ucontext_t *ucontext;
+    EXCEPTION_RECORD rec = { .ExceptionAddress = (void *)RIP_sig( (ucontext_t *)sigcontext ) };
     struct xcontext context;
 
+#ifdef __FreeBSD__
+    if (foreign_thread_signal( signal, siginfo, sigcontext )) return;
+#endif
+    ucontext = init_handler( sigcontext );
+
     save_context( &context, sigcontext );
 
     switch (siginfo->si_code)
@@ -2868,18 +3017,1267 @@ static void usr1_handler( int signal, siginfo_t *sigin
     }
 }
 
-#if defined(__APPLE__) || defined(__linux__)
+#ifdef __FreeBSD__
+/* Linux syscall emulation for WINE_HACK_NATIVE_SYSCALLS.
+ *
+ * Easy Anti-Cheat's "Wine module mapping" (and maybe other Proton-aware code)
+ * runs raw *Linux* x86-64 syscalls from code it places at 0x7001'0000'0000 and
+ * above.  On Linux, Wine lets those reach the kernel.  Here they would reach
+ * the FreeBSD kernel with Linux numbers and Linux flag bits, so winesud
+ * blocks them and sigsys_handler sends them to linux_syscall_emulate(), which
+ * runs the FreeBSD equivalent and returns a Linux-style result in %rax
+ * (value, or -errno).  Unknown calls are logged and return -ENOSYS, so a
+ * WINEDEBUG=+seh log lists exactly what is still missing. */
+#include <errno.h>
+#include <dirent.h>
+#include <dlfcn.h>
+#include <kenv.h>
+#include <poll.h>
+#include <sys/random.h>
+#include <sys/resource.h>
+#include <sys/uio.h>
+#include <sys/mount.h>
+#include <sys/ptrace.h>
+#include <sys/stat.h>
+#include <sys/sysctl.h>
+#include <sys/thr.h>
+#include <sys/user.h>
+#include <time.h>
+
+#define LNX_ENOSYS 38
+
+/* FreeBSD errno -> Linux errno.  1..34 are the same on both. */
+static long linux_errno( int e )
+{
+    if (e >= 1 && e <= 34) return e;
+    switch (e)
+    {
+    case EAGAIN:       return 11;
+    case EDEADLK:      return 35;
+    case ENAMETOOLONG: return 36;
+    case ENOLCK:       return 37;
+    case ENOSYS:       return 38;
+    case ENOTEMPTY:    return 39;
+    case ELOOP:        return 40;
+    case EOVERFLOW:    return 75;
+    case EOPNOTSUPP:   return 95;
+    case ETIMEDOUT:    return 110;
+    case EINPROGRESS:  return 115;
+    default:           return 22;  /* EINVAL */
+    }
+}
+
+/* Linux open(2) flags -> FreeBSD.  The access mode (low 2 bits) is the same. */
+static int linux_oflags( long f )
+{
+    int r = f & 3;
+    if (f & 0x40)     r |= O_CREAT;
+    if (f & 0x80)     r |= O_EXCL;
+    if (f & 0x100)    r |= O_NOCTTY;
+    if (f & 0x200)    r |= O_TRUNC;
+    if (f & 0x400)    r |= O_APPEND;
+    if (f & 0x800)    r |= O_NONBLOCK;
+    if (f & 0x1000)   r |= O_DSYNC;     /* also part of O_SYNC (0x101000) */
+    if (f & 0x101000) r |= (f & 0x100000) ? O_SYNC : 0;
+    if (f & 0x4000)   r |= O_DIRECT;
+    if (f & 0x10000)  r |= O_DIRECTORY;
+    if (f & 0x20000)  r |= O_NOFOLLOW;
+    if (f & 0x80000)  r |= O_CLOEXEC;
+#ifdef O_PATH
+    if (f & 0x200000) r |= O_PATH;
+#endif
+    return r;                           /* O_LARGEFILE (0x8000): nothing to do */
+}
+
+/* Linux mmap(2) flags -> FreeBSD, or -1 for bits we cannot express. */
+static int linux_mmap_flags( long f )
+{
+    int r = f & 3;                      /* MAP_SHARED 1, MAP_PRIVATE 2: same */
+    if (f & 0x10)     r |= MAP_FIXED;
+    if (f & 0x20)     r |= MAP_ANON;
+    if (f & 0x40)     r |= MAP_32BIT;
+    if (f & 0x100000) r |= MAP_FIXED | MAP_EXCL;   /* MAP_FIXED_NOREPLACE */
+    /* ignored hints: GROWSDOWN 0x100, DENYWRITE 0x800, EXECUTABLE 0x1000,
+     * LOCKED 0x2000, NORESERVE 0x4000, POPULATE 0x8000, NONBLOCK 0x10000 */
+    if (f & ~(0x3 | 0x10 | 0x20 | 0x40 | 0x100000 | 0x100 | 0x800 | 0x1000 |
+              0x2000 | 0x4000 | 0x8000 | 0x10000)) return -1;
+    return r;
+}
+
+/* Linux fcntl(2) command -> FreeBSD, or -1 if unknown. */
+static int linux_fcntl_cmd( long c )
+{
+    switch (c)
+    {
+    case 0: return F_DUPFD;
+    case 1: return F_GETFD;
+    case 2: return F_SETFD;
+    case 3: return F_GETFL;
+    case 4: return F_SETFL;
+    case 1030: return F_DUPFD_CLOEXEC;
+    case 1033: return F_ADD_SEALS;      /* seal bits are the same on both */
+    case 1034: return F_GET_SEALS;
+    default: return -1;
+    }
+}
+
+/* Linux x86-64 struct stat (144 bytes). */
+struct linux_stat
+{
+    uint64_t st_dev, st_ino, st_nlink;
+    uint32_t st_mode, st_uid, st_gid, pad0;
+    uint64_t st_rdev;
+    int64_t  st_size, st_blksize, st_blocks;
+    int64_t  st_atime_sec, st_atime_nsec, st_mtime_sec, st_mtime_nsec, st_ctime_sec, st_ctime_nsec;
+    int64_t  reserved[3];
+};
+
+static void to_linux_stat( const struct stat *s, struct linux_stat *l )
+{
+    memset( l, 0, sizeof(*l) );
+    l->st_dev = s->st_dev;      l->st_ino = s->st_ino;   l->st_nlink = s->st_nlink;
+    l->st_mode = s->st_mode;    l->st_uid = s->st_uid;   l->st_gid = s->st_gid;
+    l->st_rdev = s->st_rdev;    l->st_size = s->st_size;
+    l->st_blksize = s->st_blksize; l->st_blocks = s->st_blocks;
+    l->st_atime_sec = s->st_atim.tv_sec; l->st_atime_nsec = s->st_atim.tv_nsec;
+    l->st_mtime_sec = s->st_mtim.tv_sec; l->st_mtime_nsec = s->st_mtim.tv_nsec;
+    l->st_ctime_sec = s->st_ctim.tv_sec; l->st_ctime_nsec = s->st_ctim.tv_nsec;
+}
+
+/* Linux AT_* flags -> FreeBSD. */
+static int linux_at_flags( long f )
+{
+    int r = 0;
+    if (f & 0x100)  r |= AT_SYMLINK_NOFOLLOW;
+    if (f & 0x1000) r |= AT_EMPTY_PATH;
+    return r;
+}
+
+/* For "/proc/self/X" or "/proc/<our pid>/X" return "X"; NULL for any other
+ * path.  FreeBSD has no Linux-style /proc for native processes, so the
+ * callers below fake the few entries Proton-aware code reads. */
+static const char *proc_self_sub( const char *path )
+{
+    const char *p;
+    char *end;
+    long n;
+
+    if (strncmp( path, "/proc/", 6 )) return NULL;
+    p = path + 6;
+    if (!strncmp( p, "self/", 5 )) return p + 5;
+    n = strtol( p, &end, 10 );
+    if (end == p || *end != '/' || n != getpid()) return NULL;
+    return end + 1;
+}
+
+/* "/proc/{self,<pid>}/fd/N": return N, or -1 if the path is something else. */
+static int proc_self_fd( const char *path )
+{
+    const char *p = proc_self_sub( path );
+    char *end;
+    long n;
+
+    if (!p || strncmp( p, "fd/", 3 )) return -1;
+    p += 3;
+    n = strtol( p, &end, 10 );
+    return (end != p && !*end && n >= 0 && n < INT_MAX) ? (int)n : -1;
+}
+
+/* Full path of our own executable (what Linux /proc/self/exe points to). */
+static int self_exe_path( char *buf, size_t size )
+{
+    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1 };
+    size_t len = size;
+
+    if (sysctl( mib, 4, buf, &len, NULL, 0 ) == -1) return -1;
+    return (int)strlen( buf );
+}
+
+/*
+ * process_vm_readv/writev (Linux 310/311) for EAC's Linux module, which
+ * reads the game child it traces (PLAN 51).  FreeBSD has neither syscall
+ * (roadmap gap 1); linprocfs's /compat/linux/proc/<pid>/mem gives the same
+ * access (proc_rwmem, same-user rule p_candebug) with pread/pwrite at the
+ * remote address.  Linux semantics: copy iovec by iovec, return the bytes
+ * moved; a short copy stops there; -errno only when nothing moved
+ * (ESRCH for a missing process, EFAULT for a bad remote address).
+ * struct iovec is the same on both systems.  Runs in the SIGSYS handler:
+ * open/pread/pwrite/close only.
+ */
+static long linux_process_vm( int write, pid_t pid, const struct iovec *liov, unsigned long lcnt,
+                              const struct iovec *riov, unsigned long rcnt )
+{
+    char memp[64];
+    unsigned long li = 0, ri = 0;
+    size_t loff = 0, roff = 0;
+    long total = 0;
+    int fd;
+
+    if (lcnt > 1024 || rcnt > 1024) return -22;          /* EINVAL, like Linux UIO_MAXIOV */
+    snprintf( memp, sizeof(memp), "/compat/linux/proc/%d/mem", (int)pid );
+    if ((fd = open( memp, write ? O_RDWR : O_RDONLY )) == -1)
+        return errno == ENOENT ? -3 : -linux_errno( errno );   /* ESRCH */
+    while (li < lcnt && ri < rcnt)
+    {
+        size_t lleft = liov[li].iov_len - loff, rleft = riov[ri].iov_len - roff;
+        size_t n = lleft < rleft ? lleft : rleft;
+        ssize_t got;
+
+        if (!lleft) { li++; loff = 0; continue; }
+        if (!rleft) { ri++; roff = 0; continue; }
+        got = write ? pwrite( fd, (char *)liov[li].iov_base + loff, n, (off_t)((char *)riov[ri].iov_base + roff - (char *)0) )
+                    : pread( fd, (char *)liov[li].iov_base + loff, n, (off_t)((char *)riov[ri].iov_base + roff - (char *)0) );
+        if (got <= 0)
+        {
+            if (!total) total = got == 0 ? -14 : -linux_errno( errno );   /* EFAULT */
+            break;
+        }
+        total += got;
+        loff += got;
+        roff += got;
+        if ((size_t)got < n) break;                    /* partial: stop, like Linux */
+    }
+    close( fd );
+    TRACE_(seh)( "process_vm_%s(%d) = %ld\n", write ? "writev" : "readv", (int)pid, total );
+    return total;
+}
+
+/* "/compat/linux/proc/<pid>/<sub>" (linprocfs, which Proton on FreeBSD
+ * needs mounted) when that file exists: Linux-format proc files for any
+ * process, native ones too.  0 if not there. */
+static int linprocfs_path( pid_t pid, const char *sub, char *buf, size_t size )
+{
+    int n = snprintf( buf, size, "/compat/linux/proc/%d/%s", (int)pid, sub );
+    return n > 0 && (size_t)n < size && !strstr( sub, ".." ) && access( buf, F_OK ) == 0;
+}
+
+/* Full path of another process's executable (Linux /proc/<pid>/exe);
+ * -1 with errno ESRCH when there is no such process. */
+static int pid_exe_path( pid_t pid, char *buf, size_t size )
+{
+    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, pid };
+    size_t len = size;
+
+    if (sysctl( mib, 4, buf, &len, NULL, 0 ) == -1) return -1;
+    return (int)strlen( buf );
+}
+
+/* Build Linux /proc/self/maps text from the kernel's view of our memory
+ * (KERN_PROC_VMMAP, the same data `procstat -v` prints) into a memfd, and
+ * return that fd at offset 0.  Line format, as in Linux fs/proc/task_mmu.c:
+ *   start-end perms offset major:minor inode   path
+ * The buffers come from mmap, not malloc: we are inside a signal handler. */
+/* The EAC stand-in's generator (eac_proc_maps_fd, PLAN 85) writes the
+ * same text with Linux's device numbers, s/p, [stack], anonymous offset 0
+ * and memfd names; the code below stays as the fallback. */
+static long (*eac_proc_maps_fd)( int pid, long lflags );
+
+static long linux_proc_maps_fd( pid_t pid, long lflags )
+{
+    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid };
+    size_t len = 0, cap, out = 0;
+    char *raw, *text, *p;
+    int fd;
+
+    if (eac_proc_maps_fd) return eac_proc_maps_fd( pid, lflags );
+
+    if (sysctl( mib, 4, NULL, &len, NULL, 0 ) == -1) return errno == ESRCH ? -2 : -linux_errno( errno );
+    len = len * 4 / 3;                          /* the map can grow meanwhile */
+    raw = mmap( NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0 );
+    if (raw == MAP_FAILED) return -12;          /* ENOMEM */
+    if (sysctl( mib, 4, raw, &len, NULL, 0 ) == -1)
+    {
+        munmap( raw, len * 4 / 3 );
+        return -linux_errno( errno );
+    }
+    cap = len * 2 + 65536;                      /* text is ~1 line per ~1.3 KB record */
+    text = mmap( NULL, cap, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0 );
+    if (text == MAP_FAILED) { munmap( raw, len * 4 / 3 ); return -12; }
+
+    for (p = raw; p < raw + len; )
+    {
+        struct kinfo_vmentry *kve = (struct kinfo_vmentry *)p;
+        const char *name = kve->kve_path;
+        int n;
+
+        char hidden[PATH_MAX];
+        const char *src;
+        char *dst;
+
+        if (kve->kve_structsize <= 0) break;
+        p += kve->kve_structsize;
+        /* EAC picks the first mapped object that looks like glibc and calls
+         * dlopen() from its ELF symbols.  Its match is loose (old glibc is
+         * "libc-2.31.so"): "libc-freebsd.so.7" was still taken (PLAN.md 14).
+         * So in every path except our stand-in (.../eac-glibc/libc.so.6),
+         * write "libc" as "lib_c": /lib/lib_c.so.7, lib_c6-shim/lib_c6.so,
+         * lib_cxxrt.so.1, ...  Only the stand-in still looks like libc. */
+        if (strstr( name, "libc" ) && !strstr( name, "/eac-glibc/" ))
+        {
+            for (src = name, dst = hidden; *src && dst < hidden + sizeof(hidden) - 6; )
+            {
+                if (!strncmp( src, "libc", 4 )) { memcpy( dst, "lib_c", 5 ); dst += 5; src += 4; }
+                else *dst++ = *src++;
+            }
+            *dst = 0;
+            name = hidden;
+        }
+        n = snprintf( text + out, cap - out, "%012lx-%012lx %c%c%cp %08lx %02x:%02x %lu%s%s\n",
+                      (unsigned long)kve->kve_start, (unsigned long)kve->kve_end,
+                      (kve->kve_protection & KVME_PROT_READ) ? 'r' : '-',
+                      (kve->kve_protection & KVME_PROT_WRITE) ? 'w' : '-',
+                      (kve->kve_protection & KVME_PROT_EXEC) ? 'x' : '-',
+                      (unsigned long)kve->kve_offset, 0, 0,
+                      (unsigned long)(kve->kve_type == KVME_TYPE_VNODE ? kve->kve_vn_fileid : 0),
+                      name[0] ? "                          " : "", name );
+        if (n < 0 || (size_t)n >= cap - out) break;
+        out += n;
+    }
+
+    fd = memfd_create( "proc-self-maps", (lflags & 0x80000) ? MFD_CLOEXEC : 0 );
+    if (fd != -1 && (write( fd, text, out ) != (ssize_t)out || lseek( fd, 0, SEEK_SET ) == -1))
+    {
+        close( fd );
+        fd = -1;
+    }
+    TRACE_(seh)( "faked /proc/%d/maps: %zu bytes, fd %d\n", (int)pid, out, fd );
+    munmap( text, cap );
+    munmap( raw, len * 4 / 3 );
+    return fd == -1 ? -linux_errno( errno ) : fd;
+}
+
+/* Linux open() of /proc/.../fd/N makes a NEW open file description at
+ * offset 0.  dup() shares the old one's offset, so rewind the copy (the
+ * module was just written, so its offset is at the end). */
+static long reopen_proc_fd( int fd, long lflags )
+{
+    int r = fcntl( fd, (lflags & 0x80000) ? F_DUPFD_CLOEXEC : F_DUPFD, 0 );
+
+    if (r == -1) return -linux_errno( errno );
+    if (!(lflags & 0x400)) lseek( r, 0, SEEK_SET );   /* unless O_APPEND */
+    return r;
+}
+
+/* Linux /sys/class/dmi/id/<file> -> FreeBSD kenv name (SMBIOS, same data). */
+static const struct { const char *file, *kenv; int root_only; } dmi_files[] =
+{
+    { "sys_vendor",      "smbios.system.maker",   0 },
+    { "product_name",    "smbios.system.product", 0 },
+    { "product_version", "smbios.system.version", 0 },
+    { "product_family",  "smbios.system.family",  0 },
+    { "product_sku",     "smbios.system.sku",     0 },
+    { "product_serial",  "smbios.system.serial",  1 },   /* 0400 root on Linux */
+    { "product_uuid",    "smbios.system.uuid",    1 },
+    { "board_vendor",    "smbios.planar.maker",   0 },
+    { "board_name",      "smbios.planar.product", 0 },
+    { "board_version",   "smbios.planar.version", 0 },
+    { "board_serial",    "smbios.planar.serial",  1 },
+    { "bios_vendor",     "smbios.bios.vendor",    0 },
+    { "bios_version",    "smbios.bios.version",   0 },
+    { "bios_date",       "smbios.bios.reldate",   0 },
+    { "chassis_vendor",  "smbios.chassis.maker",  0 },
+    { "chassis_version", "smbios.chassis.version",0 },
+    { "chassis_serial",  "smbios.chassis.serial", 1 },
+};
+
+/* "/proc/<pid>/<file>" naming a process other than ours: returns the
+ * <file> part and sets *pid, else NULL.  EAC reads its parent's name via
+ * getppid() + /proc/<ppid>/comm (ppid is 1 after Wine's double fork). */
+static const char *proc_other_sub( const char *path, pid_t *pid )
+{
+    char *end;
+    long n;
+
+    if (strncmp( path, "/proc/", 6 )) return NULL;
+    n = strtol( path + 6, &end, 10 );
+    if (end == path + 6 || *end != '/' || n <= 0 || n == getpid()) return NULL;
+    *pid = n;
+    return end + 1;
+}
+
+/*
+ * Linux files that do not exist for a native FreeBSD process, faked for
+ * Proton-aware code (EAC reads /proc/self/status for TracerPid and the
+ * /sys/class/dmi/id files as hardware ids).  Writes the content into buf
+ * and returns its length; -1 if the path is not one of ours; -13 (EACCES)
+ * for root-only files, like Linux for a normal user.  *mode gets the
+ * Linux file mode.
+ */
+/* PLAN 109: Linux's comm (and status Name:) is the main thread's name, which
+ * Wine sets to the exe name (prctl there, pthread_set_name_np in env.c
+ * here).  The kernel's p_comm stays the executable's name ("wine"); the
+ * first thread in kinfo_proc is the main thread while it lives. */
+static const char *linux_comm( const struct kinfo_proc *kp )
+{
+    return kp->ki_tdname[0] ? kp->ki_tdname : kp->ki_comm;
+}
+
+static int linux_virtual_file( const char *path, char *buf, size_t size, int *mode )
+{
+    const char *sub = proc_self_sub( path );
+    unsigned int i;
+
+    *mode = 0100444;                                       /* S_IFREG | 0444 */
+    if (!sub)
+    {
+        pid_t opid;
+        const char *osub = proc_other_sub( path, &opid );
+
+        if (osub && !strcmp( osub, "cmdline" ))
+        {
+            /* real NUL-separated arguments of that process; ENOENT if gone */
+            int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ARGS, opid };
+            size_t len = size;
+            if (sysctl( mib, 4, buf, &len, NULL, 0 ) != 0) return errno == ESRCH ? -2 : 0;
+            return (int)len;
+        }
+        if (osub && (!strcmp( osub, "comm" ) || !strcmp( osub, "status" )))
+        {
+            /* real data of that process from the kernel (pid 1 is "init") */
+            int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, opid };
+            struct kinfo_proc kp;
+            size_t len = sizeof(kp);
+            int n;
+
+            if (sysctl( mib, 4, &kp, &len, NULL, 0 ) != 0 || len < sizeof(kp)) return -2;   /* ENOENT */
+            if (!strcmp( osub, "comm" )) return snprintf( buf, size, "%.15s\n", linux_comm( &kp ) );
+            n = snprintf( buf, size,
+                          "Name:\t%.15s\nState:\tS (sleeping)\nTgid:\t%d\nPid:\t%d\nPPid:\t%d\n"
+                          "TracerPid:\t%d\nUid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\nThreads:\t%d\n",
+                          linux_comm( &kp ), kp.ki_pid, kp.ki_pid, kp.ki_ppid, kp.ki_tracer,
+                          kp.ki_ruid, kp.ki_uid, kp.ki_svuid, kp.ki_uid,
+                          kp.ki_rgid, kp.ki_groups[0], kp.ki_svgid, kp.ki_groups[0], kp.ki_numthreads );
+            return n < 0 ? 0 : ((size_t)n >= size ? (int)size - 1 : n);
+        }
+    }
+    if (sub && !strcmp( sub, "status" ))
+    {
+        int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid() };
+        struct kinfo_proc kp;
+        size_t len = sizeof(kp);
+        char exe[PATH_MAX];
+        const char *name = "wine";
+        int threads = 1, n;
+
+        if (self_exe_path( exe, sizeof(exe) ) > 0 && strrchr( exe, '/' )) name = strrchr( exe, '/' ) + 1;
+        if (sysctl( mib, 4, &kp, &len, NULL, 0 ) == 0 && len >= sizeof(kp))
+        {
+            threads = kp.ki_numthreads;
+            name = linux_comm( &kp );                      /* PLAN 109 */
+        }
+        n = snprintf( buf, size,
+                      "Name:\t%.15s\nUmask:\t0022\nState:\tS (sleeping)\nTgid:\t%d\nNgid:\t0\n"
+                      "Pid:\t%d\nPPid:\t%d\nTracerPid:\t0\nUid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\n"
+                      "FDSize:\t256\nGroups:\t\nThreads:\t%d\nSeccomp:\t0\n",
+                      name, getpid(), getpid(), getppid(), getuid(), geteuid(), geteuid(), geteuid(),
+                      getgid(), getegid(), getegid(), getegid(), threads );
+        return n < 0 ? 0 : ((size_t)n >= size ? (int)size - 1 : n);
+    }
+    if (sub && !strcmp( sub, "comm" ))                     /* thread-group name + newline */
+    {
+        int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid() };
+        struct kinfo_proc kp;
+        size_t len = sizeof(kp);
+        char exe[PATH_MAX];
+        const char *name = "wine";
+        if (self_exe_path( exe, sizeof(exe) ) > 0 && strrchr( exe, '/' )) name = strrchr( exe, '/' ) + 1;
+        if (sysctl( mib, 4, &kp, &len, NULL, 0 ) == 0 && len >= sizeof(kp)) name = linux_comm( &kp );   /* PLAN 109 */
+        return snprintf( buf, size, "%.15s\n", name );
+    }
+    if (sub && !strcmp( sub, "cmdline" ))                  /* NUL-separated arguments */
+    {
+        int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ARGS, getpid() };
+        size_t len = size;
+        return sysctl( mib, 4, buf, &len, NULL, 0 ) == 0 ? (int)len : 0;
+    }
+    if (!strcmp( path, "/proc/cpuinfo" ))
+    {
+        char model[128] = "unknown";
+        size_t len = sizeof(model);
+        int ncpu = sysconf( _SC_NPROCESSORS_ONLN ), i, n = 0;
+        unsigned int r[4] = { 0 };
+        char vendor[13] = { 0 };
+
+        sysctlbyname( "hw.model", model, &len, NULL, 0 );
+        __asm__ volatile( "cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(0), "c"(0) );
+        memcpy( vendor, &r[1], 4 ); memcpy( vendor + 4, &r[3], 4 ); memcpy( vendor + 8, &r[2], 4 );
+        for (i = 0; i < ncpu && n < (int)size - 256; i++)
+            n += snprintf( buf + n, size - n, "processor\t: %d\nvendor_id\t: %s\nmodel name\t: %s\n"
+                           "physical id\t: 0\ncore id\t\t: %d\ncpu cores\t: %d\nflags\t\t: fpu sse sse2 ssse3 sse4_1 sse4_2 avx avx2\n\n",
+                           i, vendor, model, i, ncpu );
+        return n;
+    }
+    if (!strcmp( path, "/proc/mounts" ) || !strcmp( path, "/etc/mtab" ) || (sub && !strcmp( sub, "mounts" )))
+    {
+        /* Linux mounts format from the real mount table (getfsstat):
+         *   source mountpoint fstype rw|ro 0 0
+         * Real data, not a disguise; ENOENT here never happens on Linux. */
+        int cnt = getfsstat( NULL, 0, MNT_NOWAIT ), n = 0;
+        size_t bytes;
+        struct statfs *fs;
+
+        if (cnt <= 0) return 0;
+        bytes = (size_t)(cnt + 4) * sizeof(*fs);           /* room for new mounts meanwhile */
+        fs = mmap( NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0 );  /* signal handler: no malloc */
+        if (fs == MAP_FAILED) return 0;
+        cnt = getfsstat( fs, (long)bytes, MNT_NOWAIT );
+        for (i = 0; cnt > 0 && i < (unsigned int)cnt && n < (int)size - 1; i++)
+        {
+            int w = snprintf( buf + n, size - n, "%s %s %s %s 0 0\n", fs[i].f_mntfromname,
+                              fs[i].f_mntonname, fs[i].f_fstypename,
+                              (fs[i].f_flags & MNT_RDONLY) ? "ro" : "rw" );
+            if (w < 0 || w >= (int)(size - n)) break;      /* keep whole lines only */
+            n += w;
+        }
+        munmap( fs, bytes );
+        return n;
+    }
+    /* Linux files FreeBSD lacks or answers differently (PLAN 71 audit; same
+     * as the EAC stand-in): /etc/mtab (above, = /proc/mounts), /etc/hostname,
+     * and container probes under an unreadable /run (EACCES here, ENOENT on
+     * a Linux host outside a container). */
+    if (!strcmp( path, "/etc/hostname" ))
+    {
+        int n;
+        if (gethostname( buf, size - 2 )) return -2;
+        buf[size - 2] = 0;
+        n = strlen( buf );
+        buf[n++] = '\n';
+        return n;
+    }
+    if ((!strncmp( path, "/run/host/", 10 ) || !strcmp( path, "/run/.containerenv" )) &&
+        access( path, F_OK ) == -1 && errno == EACCES)
+        return -2;
+    if (!strcmp( path, "/proc/modules" ))
+    {
+        /* Linux format from the real kernel module list (PLAN 71; same as
+         * the EAC stand-in's): linprocfs leaves it empty, Linux never does.
+         * "<name> <size> <refs> - Live 0x0000000000000000", kernel left out. */
+        struct kld_file_stat st;
+        int id, n = 0;
+        for (id = kldnext( 0 ); id > 0 && n + 128 < (int)size; id = kldnext( id ))
+        {
+            char name[MAXPATHLEN], *dot;
+            int w;
+            st.version = sizeof(st);
+            if (kldstat( id, &st )) continue;
+            snprintf( name, sizeof(name), "%s", st.name );
+            if ((dot = strstr( name, ".ko" )) && !dot[3]) *dot = 0;
+            if (!strcmp( name, "kernel" )) continue;
+            w = snprintf( buf + n, size - n, "%s %zu %d - Live 0x0000000000000000\n",
+                          name, st.size, st.refs > 0 ? st.refs - 1 : 0 );
+            if (w < 0 || w >= (int)(size - n)) break;
+            n += w;
+        }
+        return n;
+    }
+    if (!strcmp( path, "/proc/meminfo" ))
+    {
+        unsigned long physmem = 0;
+        unsigned int free_pages = 0, inact = 0;
+        size_t len = sizeof(physmem);
+        sysctlbyname( "hw.physmem", &physmem, &len, NULL, 0 );
+        len = sizeof(free_pages); sysctlbyname( "vm.stats.vm.v_free_count", &free_pages, &len, NULL, 0 );
+        len = sizeof(inact); sysctlbyname( "vm.stats.vm.v_inactive_count", &inact, &len, NULL, 0 );
+        return snprintf( buf, size, "MemTotal:       %lu kB\nMemFree:        %lu kB\nMemAvailable:   %lu kB\n"
+                         "SwapTotal:      0 kB\nSwapFree:       0 kB\n",
+                         physmem / 1024, (unsigned long)free_pages * getpagesize() / 1024,
+                         ((unsigned long)free_pages + inact) * getpagesize() / 1024 );
+    }
+    if (!strncmp( path, "/sys/class/dmi/id/", 18 ) || !strncmp( path, "/sys/devices/virtual/dmi/id/", 28 ))
+    {
+        /* /sys/class/dmi/id is a symlink to /sys/devices/virtual/dmi/id on Linux */
+        const char *file = path[5] == 'c' ? path + 18 : path + 28;
+        for (i = 0; i < ARRAY_SIZE(dmi_files); i++)
+        {
+            int n;
+            if (strcmp( file, dmi_files[i].file )) continue;
+            if (dmi_files[i].root_only && geteuid() != 0) { *mode = 0100400; return -13; }
+            if ((n = kenv( KENV_GET, dmi_files[i].kenv, buf, (int)size - 1 )) <= 0) return -1;
+            n = strlen( buf );
+            buf[n++] = '\n';                               /* sysfs values end in newline */
+            return n;
+        }
+    }
+    return -1;
+}
+
+/* A Linux-format stat for a faked file (regular file, size of content). */
+static void fake_linux_stat( struct linux_stat *l, int mode, long size )
+{
+    memset( l, 0, sizeof(*l) );
+    l->st_mode = mode;
+    l->st_nlink = 1;
+    l->st_uid = 0;
+    l->st_size = size;
+    l->st_blksize = 4096;
+}
+
+/* stat()-family of a faked path: 1 and *ret set if handled, 0 if not ours.
+ * nofollow: lstat / AT_SYMLINK_NOFOLLOW (only matters for the symlinks
+ * /proc/self/exe and /proc/self/fd/N).  The /proc/self entries whose open()
+ * is emulated (maps, exe, fd/N) must stat too: FreeBSD has no /proc for
+ * native processes, so the real stat() said ENOENT, which never happens on
+ * Linux (EAC: "Failed to get the process' path", Helldivers 2, PLAN 38). */
+static int linux_stat_virtual( const char *path, struct linux_stat *out, long *ret, int nofollow )
+{
+    char buf[4096];
+    const char *sub = proc_self_sub( path );
+    struct stat st;
+    int mode, fd, n;
+
+    if (sub && (!strcmp( sub, "exe" ) || proc_self_fd( path ) != -1))
+    {
+        if (nofollow)                                      /* the link itself, like Linux */
+        {
+            fake_linux_stat( out, 0120777, 64 );           /* S_IFLNK | 0777 */
+            *ret = 0;
+            return 1;
+        }
+        if (!strcmp( sub, "exe" ))                         /* follow: the real executable */
+            n = self_exe_path( buf, sizeof(buf) ) > 0 ? stat( buf, &st ) : -1;
+        else                                               /* follow: whatever fd N is */
+            n = (fd = proc_self_fd( path )) != -1 ? fstat( fd, &st ) : -1;
+        if (n == -1) *ret = -linux_errno( errno );
+        else { to_linux_stat( &st, out ); *ret = 0; }
+        return 1;
+    }
+    if (sub && (!strcmp( sub, "maps" ) || !strcmp( sub, "fd" ) || !*sub))
+    {
+        /* maps: Linux proc files report size 0; fd and /proc/self/: directories */
+        fake_linux_stat( out, !strcmp( sub, "maps" ) ? 0100444 : 040500, 0 );
+        *ret = 0;
+        return 1;
+    }
+    if (!sub)
+    {
+        /* Another process (PLAN 51): EAC stat()s its child's maps. */
+        pid_t opid;
+        const char *osub = proc_other_sub( path, &opid );
+        int alive;
+
+        if (osub)
+        {
+            int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, opid };
+            struct kinfo_proc kp;
+            size_t klen = sizeof(kp);
+
+            alive = sysctl( mib, 4, &kp, &klen, NULL, 0 ) == 0 && klen >= sizeof(kp);
+            if (!alive) { *ret = -2; return 1; }          /* ENOENT, like Linux */
+            if (!strcmp( osub, "exe" ))
+            {
+                if (nofollow) { fake_linux_stat( out, 0120777, 64 ); *ret = 0; return 1; }
+                n = pid_exe_path( opid, buf, sizeof(buf) ) > 0 ? stat( buf, &st ) : -1;
+                if (n == -1) *ret = -linux_errno( errno );
+                else { to_linux_stat( &st, out ); *ret = 0; }
+                return 1;
+            }
+            if (!strcmp( osub, "maps" ) || !*osub)
+            {
+                fake_linux_stat( out, !*osub ? 040555 : 0100444, 0 );
+                *ret = 0;
+                return 1;
+            }
+            if (!strcmp( osub, "comm" ) || !strcmp( osub, "status" ) || !strcmp( osub, "cmdline" ))
+                ;                                          /* faked below */
+            else if (linprocfs_path( opid, osub, buf, sizeof(buf) ))
+            {
+                if (stat( buf, &st ) == -1) *ret = -linux_errno( errno );
+                else { to_linux_stat( &st, out ); *ret = 0; }
+                return 1;
+            }
+        }
+    }
+    n = linux_virtual_file( path, buf, sizeof(buf), &mode );
+    if (n == -1) return 0;
+    if (n == -2) { *ret = -2; return 1; }                 /* no such process */
+    fake_linux_stat( out, mode, n < 0 ? 0 : (strncmp( path, "/proc/", 6 ) ? n : 0) );
+    *ret = 0;                                              /* stat works on 0400 files too */
+    return 1;
+}
+
+/* open()/openat() of a /proc path.  Returns 1 and sets *ret (fd or
+ * -errno) when the path is ours to handle, 0 to let the real open() run. */
+static int linux_open_proc( const char *path, long lflags, long *ret )
+{
+    const char *sub = proc_self_sub( path );
+    char exe[PATH_MAX], text[4096];
+    int fd, mode, n;
+
+    if ((fd = proc_self_fd( path )) != -1) { *ret = reopen_proc_fd( fd, lflags ); return 1; }
+    if ((n = linux_virtual_file( path, text, sizeof(text), &mode )) != -1)
+    {
+        if (n < 0) { *ret = n; return 1; }                 /* -EACCES / -ENOENT */
+        fd = memfd_create( "linux-virtual-file", (lflags & 0x80000) ? MFD_CLOEXEC : 0 );
+        if (fd != -1 && (write( fd, text, n ) != n || lseek( fd, 0, SEEK_SET ) == -1)) { close( fd ); fd = -1; }
+        *ret = fd == -1 ? -linux_errno( errno ) : fd;
+        TRACE_(seh)( "faked %s: %d bytes\n", debugstr_a( path ), n );
+        return 1;
+    }
+    if (!sub)
+    {
+        pid_t opid;
+        const char *osub;
+
+        if (strncmp( path, "/proc/", 6 )) return 0;
+        /* Another process (EAC's traced game child, PLAN 51): maps built
+         * like ours, exe opened through its path, anything else from
+         * linprocfs, which has Linux-format files for every process. */
+        if ((osub = proc_other_sub( path, &opid )))
+        {
+            if (!strcmp( osub, "maps" )) { *ret = linux_proc_maps_fd( opid, lflags ); return 1; }
+            if (!strcmp( osub, "exe" ) && pid_exe_path( opid, exe, sizeof(exe) ) > 0)
+            {
+                fd = open( exe, linux_oflags( lflags ) );
+                *ret = fd == -1 ? -linux_errno( errno ) : fd;
+                return 1;
+            }
+            if (linprocfs_path( opid, osub, exe, sizeof(exe) ))
+            {
+                fd = open( exe, linux_oflags( lflags ) );
+                *ret = fd == -1 ? -linux_errno( errno ) : fd;
+                TRACE_(seh)( "%s -> %s = %ld\n", debugstr_a( path ), exe, *ret );
+                return 1;
+            }
+        }
+        WARN_(seh)( "Linux open of %s: not emulated\n", debugstr_a( path ) );
+        *ret = -2;                                       /* ENOENT */
+        return 1;
+    }
+    if (!strcmp( sub, "maps" )) { *ret = linux_proc_maps_fd( getpid(), lflags ); return 1; }
+    if (!strcmp( sub, "exe" ) && self_exe_path( exe, sizeof(exe) ) > 0)
+    {
+        fd = open( exe, linux_oflags( lflags ) );
+        *ret = fd == -1 ? -linux_errno( errno ) : fd;
+        return 1;
+    }
+    WARN_(seh)( "Linux open of %s: not emulated\n", debugstr_a( path ) );
+    *ret = -2;                                           /* ENOENT */
+    return 1;
+}
+
+/* The EAC stand-in's /proc/self/fd/N resolver (eac_fd_link, PLAN 84): names
+ * memfds ("/memfd:<name> (deleted)"), sockets and pipes as Linux does; one
+ * implementation for the module's calls before and after Wine starts. */
+static int (*eac_fd_link)( const char *path, char *buf, size_t size, long *ret );
+static void (*eac_note_shm_fn)( int fd, const char *name, void *addr, size_t len );
+
+/* readlink() of /proc/self/exe and /proc/self/fd/N.  Same contract as above. */
+static int linux_readlink_proc( const char *path, char *buf, size_t size, long *ret )
+{
+    const char *sub = proc_self_sub( path );
+    char tmp[PATH_MAX];
+    int fd, n = -1;
+
+    if (!sub)
+    {
+        /* /proc/<pid>/exe of another process: EAC starts the game in a
+         * traced child (it re-execs Wine) and checks that child's exe link
+         * right after the exec event (PLAN 50).  ENOENT if it is gone. */
+        pid_t opid;
+        const char *osub = proc_other_sub( path, &opid );
+
+        if (!osub || strcmp( osub, "exe" )) return 0;
+        if ((n = pid_exe_path( opid, tmp, sizeof(tmp) )) < 0)
+        {
+            WARN_(seh)( "Linux readlink of %s: no such process\n", debugstr_a( path ) );
+            *ret = -2;
+            return 1;
+        }
+        if ((size_t)n > size) n = size;
+        memcpy( buf, tmp, n );
+        *ret = n;
+        return 1;
+    }
+    if (eac_fd_link && eac_fd_link( path, buf, size, ret )) return 1;
+    if (!strcmp( sub, "exe" )) n = self_exe_path( tmp, sizeof(tmp) );
+    else if ((fd = proc_self_fd( path )) != -1)
+    {
+        struct kinfo_file kf;
+        kf.kf_structsize = sizeof(kf);
+        if (fcntl( fd, F_KINFO, &kf ) != -1)
+        {
+            if (kf.kf_path[0]) n = snprintf( tmp, sizeof(tmp), "%s", kf.kf_path );
+            else n = snprintf( tmp, sizeof(tmp), "anon_inode:[fd%d]", fd );
+        }
+    }
+    if (n < 0)
+    {
+        WARN_(seh)( "Linux readlink of %s: not emulated\n", debugstr_a( path ) );
+        *ret = -2;
+        return 1;
+    }
+    if ((size_t)n > size) n = size;                      /* readlink truncates, no NUL */
+    memcpy( buf, tmp, n );
+    *ret = n;
+    return 1;
+}
+
+/* Linux signal number -> FreeBSD.  1-9, 11, 13-15 are the same; the rest
+ * differ (Linux SIGUSR1 10 is FreeBSD 30, ...).  -1 = no FreeBSD match. */
+static int linux_signo( long s )
+{
+    switch (s)
+    {
+    case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 8:
+    case 9: case 11: case 13: case 14: case 15: return s;
+    case 7:  return SIGBUS;
+    case 10: return SIGUSR1;
+    case 12: return SIGUSR2;
+    case 17: return SIGCHLD;
+    case 18: return SIGCONT;
+    case 19: return SIGSTOP;
+    case 20: return SIGTSTP;
+    case 21: return SIGTTIN;
+    case 22: return SIGTTOU;
+    case 23: return SIGURG;
+    case 24: return SIGXCPU;
+    case 25: return SIGXFSZ;
+    case 26: return SIGVTALRM;
+    case 27: return SIGPROF;
+    case 28: return SIGWINCH;
+    case 29: return SIGIO;
+    case 31: return SIGSYS;
+    default: return -1;
+    }
+}
+
+/* Linux clockid -> FreeBSD (only the common ones). */
+static int linux_clockid( long c )
+{
+    switch (c)
+    {
+    case 0: return CLOCK_REALTIME;
+    case 1: return CLOCK_MONOTONIC;
+    case 2: return CLOCK_PROCESS_CPUTIME_ID;
+    case 3: return CLOCK_THREAD_CPUTIME_ID;
+    case 4: return CLOCK_MONOTONIC;        /* MONOTONIC_RAW */
+    case 5: return CLOCK_REALTIME_FAST;    /* REALTIME_COARSE */
+    case 6: return CLOCK_MONOTONIC_FAST;   /* MONOTONIC_COARSE */
+    case 7: return CLOCK_UPTIME;           /* BOOTTIME */
+    default: return -1;
+    }
+}
+
+/* Linux RLIMIT_* -> FreeBSD (struct rlimit is the same: two 64-bit values). */
+static int linux_rlimit( long r )
+{
+    static const int map[] = { RLIMIT_CPU, RLIMIT_FSIZE, RLIMIT_DATA, RLIMIT_STACK, RLIMIT_CORE,
+                               RLIMIT_RSS, RLIMIT_NPROC, RLIMIT_NOFILE, RLIMIT_MEMLOCK, RLIMIT_AS };
+    return (r >= 0 && r < (long)ARRAY_SIZE(map)) ? map[r] : -1;
+}
+
+/* Linux getdents64 from FreeBSD getdirentries.  struct linux_dirent64 is
+ * { u64 ino; s64 off; u16 reclen; u8 type; char name[]; } with 8-byte
+ * aligned records; DT_* values are the same.  A Linux record is never
+ * larger than the FreeBSD one for the same name (19-byte vs 24-byte
+ * header), so a FreeBSD read of `count` bytes always fits once converted. */
+static long linux_getdents64( int fd, char *out, size_t count )
+{
+    size_t cap = count < 65536 ? count : 65536, used = 0;
+    char *tmp, *p;
+    off_t base;
+    ssize_t n;
+
+    if ((tmp = mmap( NULL, cap, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0 )) == MAP_FAILED)
+        return -12;                                     /* ENOMEM; no malloc in a signal handler */
+    if ((n = getdirentries( fd, tmp, cap, &base )) < 0)
+    {
+        n = -linux_errno( errno );
+        munmap( tmp, cap );
+        return n;
+    }
+    for (p = tmp; p < tmp + n; )
+    {
+        struct dirent *de = (struct dirent *)p;
+        size_t rec = (19 + de->d_namlen + 1 + 7) & ~(size_t)7;
+
+        if (!de->d_reclen) break;
+        p += de->d_reclen;
+        if (!de->d_fileno) continue;                    /* deleted entry */
+        if (used + rec > count) break;                  /* cannot happen, see above */
+        *(uint64_t *)(out + used) = de->d_fileno;
+        *(int64_t *)(out + used + 8) = de->d_off;
+        *(uint16_t *)(out + used + 16) = rec;
+        out[used + 18] = de->d_type;
+        memcpy( out + used + 19, de->d_name, de->d_namlen );
+        memset( out + used + 19 + de->d_namlen, 0, rec - 19 - de->d_namlen );
+        used += rec;
+    }
+    munmap( tmp, cap );
+    return used;
+}
+
+/* Linux struct sysinfo (x86-64, 112 bytes). */
+struct linux_sysinfo
+{
+    long uptime;
+    unsigned long loads[3], totalram, freeram, sharedram, bufferram, totalswap, freeswap;
+    unsigned short procs, pad;
+    unsigned long totalhigh, freehigh;
+    unsigned int mem_unit;
+    char reserved[4];
+};
+
+/*
+ * Second group of emulated Linux syscalls: what an anti-cheat module or a
+ * glibc-linked library typically uses beyond file I/O.  Returns 1 and sets
+ * *ret (value or -errno), or 0 if the call is unknown.  Pointers come from
+ * the calling code; as in the kernel, they are only as trusted as the
+ * FreeBSD call we make with them.
+ */
+static int linux_syscall_more( long nr, long a0, long a1, long a2, long a3, long *ret, const char **path )
+{
+    struct timespec ts;
+    int fl;
+
+#define MORE_RET(expr) do { long r_ = (long)(expr); *ret = (r_ == -1) ? -linux_errno( errno ) : r_; } while (0)
+    switch (nr)
+    {
+    case 7:   MORE_RET( poll( (struct pollfd *)a0, a1, a2 ) ); return 1;   /* pollfd + low POLL* bits same */
+    case 19:  MORE_RET( readv( a0, (const struct iovec *)a1, a2 ) ); return 1;
+    case 20:  MORE_RET( writev( a0, (const struct iovec *)a1, a2 ) ); return 1;
+    case 24:  sched_yield(); *ret = 0; return 1;
+    case 35:  MORE_RET( nanosleep( (const struct timespec *)a0, (struct timespec *)a1 ) ); return 1;
+    case 62:  /* kill: only "does it exist" (signal 0); signal numbers differ above 15 */
+        if (a1 != 0) return 0;
+        MORE_RET( kill( a0, 0 ) ); return 1;
+    case 234: /* tgkill(tgid, tid, 0) */
+        if (a2 != 0) return 0;
+        MORE_RET( kill( a0, 0 ) ); return 1;
+    case 63:  /* uname: Linux struct new_utsname = 6 x char[65]; the module expects Linux */
+    {
+        char *u = (char *)a0;
+        memset( u, 0, 6 * 65 );
+        strcpy( u, "Linux" );
+        if (gethostname( u + 65, 64 )) strcpy( u + 65, "localhost" );
+        strcpy( u + 130, "6.12.0" );
+        strcpy( u + 195, "#1 SMP PREEMPT_DYNAMIC" );
+        strcpy( u + 260, "x86_64" );
+        strcpy( u + 325, "(none)" );
+        *ret = 0;
+        return 1;
+    }
+    case 79:  /* getcwd: the raw syscall returns the length including the NUL */
+        if (!getcwd( (char *)a0, a1 )) *ret = -linux_errno( errno );
+        else *ret = strlen( (char *)a0 ) + 1;
+        return 1;
+    case 96:  MORE_RET( gettimeofday( (struct timeval *)a0, NULL ) ); return 1;
+    case 97:  /* getrlimit */
+        if ((fl = linux_rlimit( a0 )) < 0) { *ret = -22; return 1; }
+        MORE_RET( getrlimit( fl, (struct rlimit *)a1 ) ); return 1;
+    case 160: /* setrlimit */
+        if ((fl = linux_rlimit( a0 )) < 0) { *ret = -22; return 1; }
+        MORE_RET( setrlimit( fl, (const struct rlimit *)a1 ) ); return 1;
+    case 302: /* prlimit64(pid, resource, new, old): own process only */
+        if (a0 != 0 && a0 != getpid()) { *ret = -1; return 1; }      /* EPERM */
+        if ((fl = linux_rlimit( a1 )) < 0) { *ret = -22; return 1; }
+        if (a3 && getrlimit( fl, (struct rlimit *)a3 )) { *ret = -linux_errno( errno ); return 1; }
+        if (a2 && setrlimit( fl, (const struct rlimit *)a2 )) { *ret = -linux_errno( errno ); return 1; }
+        *ret = 0;
+        return 1;
+    case 99:  /* sysinfo */
+    {
+        struct linux_sysinfo *si = (struct linux_sysinfo *)a0;
+        unsigned long physmem = 0;
+        unsigned int free_pages = 0;
+        size_t len = sizeof(physmem);
+        double load[3] = { 0, 0, 0 };
+        int i;
+
+        memset( si, 0, sizeof(*si) );
+        clock_gettime( CLOCK_UPTIME, &ts );
+        si->uptime = ts.tv_sec;
+        getloadavg( load, 3 );
+        for (i = 0; i < 3; i++) si->loads[i] = (unsigned long)(load[i] * 65536.0);
+        sysctlbyname( "hw.physmem", &physmem, &len, NULL, 0 );
+        len = sizeof(free_pages);
+        sysctlbyname( "vm.stats.vm.v_free_count", &free_pages, &len, NULL, 0 );
+        si->totalram = physmem;
+        si->freeram = (unsigned long)free_pages * getpagesize();
+        si->procs = 300;
+        si->mem_unit = 1;
+        *ret = 0;
+        return 1;
+    }
+    case 101: /* ptrace: EAC's anti-debug check traces a forked child with raw
+               * ptrace (PTRACE_SYSCALL, GETREGS...).  The Linux->FreeBSD
+               * translation lives in eac-glibc/libeac-netfix.so (loaded by
+               * eac_libc_load, shared with the libc ptrace); without it only
+               * TRACEME works, as before (PLAN 42). */
+    {
+        static long (*raw_ptrace)( long, long, long, long );
+        if (!raw_ptrace) raw_ptrace = dlsym( RTLD_DEFAULT, "eac_netfix_ptrace_raw" );
+        if (raw_ptrace) *ret = raw_ptrace( a0, a1, a2, a3 );
+        else *ret = (a0 == 0) ? 0 : -1;                  /* else EPERM */
+        return 1;
+    }
+    case 61:  /* wait4: EAC polls its ptrace'd child with a raw wait4 after
+               * PTRACE_SYSCALL (PLAN 43).  Wait status and option bits
+               * differ from FreeBSD; libeac-netfix.so translates both. */
+    {
+        static long (*raw_wait4)( long, long, long, long );
+        if (!raw_wait4) raw_wait4 = dlsym( RTLD_DEFAULT, "eac_netfix_wait4_raw" );
+        if (!raw_wait4) return 0;                        /* stays "unimplemented" */
+        *ret = raw_wait4( a0, a1, a2, a3 );
+        return 1;
+    }
+    case 157: /* prctl */
+        switch (a0)
+        {
+        case 3:  *ret = 1; return 1;                     /* PR_GET_DUMPABLE */
+        case 1:  case 4:  case 36: case 38:              /* SET_PDEATHSIG, SET_DUMPABLE, */
+        case 0x59616d61:                                 /* SET_CHILD_SUBREAPER, NO_NEW_PRIVS, SET_PTRACER */
+            *ret = 0; return 1;
+        case 15: /* PR_SET_NAME */
+        {
+            long tid;
+            char name[16];
+            thr_self( &tid );
+            snprintf( name, sizeof(name), "%s", (const char *)a1 );
+            thr_set_name( tid, name );
+            *ret = 0;
+            return 1;
+        }
+        case 21: *ret = 0; return 1;                     /* PR_GET_SECCOMP: off */
+        default: *ret = -22; return 1;                   /* EINVAL */
+        }
+    case 201: /* time */
+    {
+        time_t t = time( NULL );
+        if (a0) *(long *)a0 = t;
+        *ret = t;
+        return 1;
+    }
+    case 204: /* sched_getaffinity(pid, size, mask): all online CPUs */
+    {
+        int ncpu = sysconf( _SC_NPROCESSORS_ONLN ), i;
+        size_t bytes = ((ncpu + 63) / 64) * 8;
+        if ((size_t)a1 < bytes) { *ret = -22; return 1; }
+        memset( (void *)a2, 0, a1 );
+        for (i = 0; i < ncpu; i++) ((unsigned char *)a2)[i / 8] |= 1 << (i % 8);
+        *ret = bytes;
+        return 1;
+    }
+    case 217: *ret = linux_getdents64( a0, (char *)a1, a2 ); return 1;
+    case 230: /* clock_nanosleep: returns the error number itself */
+        if ((fl = linux_clockid( a0 )) < 0) { *ret = -22; return 1; }
+        {
+            int r = clock_nanosleep( fl, (a1 & 1) ? TIMER_ABSTIME : 0,
+                                     (const struct timespec *)a2, (struct timespec *)a3 );
+            *ret = r ? -linux_errno( r ) : 0;
+        }
+        return 1;
+    case 231: /* exit_group */
+        _exit( a0 );
+    case 269: /* faccessat(dirfd, path, mode) */
+    case 439: /* faccessat2(dirfd, path, mode, flags) */
+    {
+        char tmp[4096];
+        int mode, n, bflags = 0;
+        long lflags = (nr == 439) ? a3 : 0;
+
+        *path = (const char *)a1;
+        n = linux_virtual_file( *path, tmp, sizeof(tmp), &mode );
+        if (n != -1) { *ret = (n < 0 && a2) ? n : ((a2 & 3) ? -13 : 0); return 1; }
+        if (lflags & 0x200) bflags |= AT_EACCESS;
+        if (lflags & 0x100) bflags |= AT_SYMLINK_NOFOLLOW;
+        MORE_RET( faccessat( a0 == -100 ? AT_FDCWD : (int)a0, *path, a2, bflags ) );
+        return 1;
+    }
+    }
+#undef MORE_RET
+    return 0;
+}
+
+/* Run one Linux syscall from the registers in ucontext.  Linux ABI:
+ * nr in rax, args in rdi rsi rdx r10 r8 r9; result in rax; the `syscall`
+ * instruction itself clobbers rcx (= return rip) and r11 (= rflags). */
+static int is_linux_syscall_rip( uintptr_t rip );   /* below, with the EAC stand-in */
+
+static void linux_syscall_emulate( ucontext_t *uc )
+{
+    long nr = RAX_sig(uc);
+    long a0 = RDI_sig(uc), a1 = RSI_sig(uc), a2 = RDX_sig(uc);
+    long a3 = R10_sig(uc), a4 = R8_sig(uc), a5 = R9_sig(uc);
+    int saved_errno = errno, fl;
+    long ret;
+    struct stat st;
+    const char *path = NULL;   /* for the trace line */
+
+#define LNX_RET(expr) do { long r_ = (long)(expr); ret = (r_ == -1) ? -linux_errno( errno ) : r_; } while (0)
+    switch (nr)
+    {
+    case 0:   LNX_RET( read( a0, (void *)a1, a2 ) ); break;
+    case 1:   LNX_RET( write( a0, (const void *)a1, a2 ) ); break;
+    case 2:   /* open */
+        path = (const char *)a0;
+        if (!linux_open_proc( path, a1, &ret )) LNX_RET( open( path, linux_oflags( a1 ), (int)a2 ) );
+        break;
+    case 3:   LNX_RET( close( a0 ) ); break;
+    case 4:   /* stat */
+    case 6:   /* lstat */
+        path = (const char *)a0;
+        if (linux_stat_virtual( path, (struct linux_stat *)a1, &ret, nr == 6 )) break;
+        if ((nr == 4 ? stat( path, &st ) : lstat( path, &st )) == -1) ret = -linux_errno( errno );
+        else { to_linux_stat( &st, (struct linux_stat *)a1 ); ret = 0; }
+        break;
+    case 5:   /* fstat */
+        if (fstat( a0, &st ) == -1) ret = -linux_errno( errno );
+        else { to_linux_stat( &st, (struct linux_stat *)a1 ); ret = 0; }
+        break;
+    case 21:  /* access: F_OK/R_OK/W_OK/X_OK are the same */
+        path = (const char *)a0;
+        {
+            char tmp[4096];
+            int mode, n = linux_virtual_file( path, tmp, sizeof(tmp), &mode );
+            if (n != -1) { ret = (n < 0 && a1) ? n : ((a1 & 3) ? -13 : 0); break; }  /* read-only files */
+        }
+        LNX_RET( access( path, a1 ) );
+        break;
+    case 102: ret = getuid(); break;
+    case 104: ret = getgid(); break;
+    case 107: ret = geteuid(); break;
+    case 108: ret = getegid(); break;
+    case 110: ret = getppid(); break;
+    case 228: /* clock_gettime: struct timespec is the same on amd64 */
+        if ((fl = linux_clockid( a0 )) == -1) { ret = -22; break; }
+        LNX_RET( clock_gettime( fl, (struct timespec *)a1 ) );
+        break;
+    case 318: LNX_RET( getrandom( (void *)a0, a1, a2 & 3 ) ); break;  /* GRND_NONBLOCK 1, GRND_RANDOM 2: same */
+    case 8:   LNX_RET( lseek( a0, a1, a2 ) ); break;   /* SEEK_* are the same */
+    case 9:   /* mmap */
+        if ((fl = linux_mmap_flags( a3 )) == -1) { ret = -22; break; }
+        {
+            void *p = mmap( (void *)a0, a1, a2, fl, (fl & MAP_ANON) ? -1 : (int)a4, a5 );
+            ret = (p == MAP_FAILED) ? -linux_errno( errno ) : (long)p;
+        }
+        break;
+    case 10:  LNX_RET( mprotect( (void *)a0, a1, a2 ) ); break;
+    case 11:  LNX_RET( munmap( (void *)a0, a1 ) ); break;
+    case 17:  LNX_RET( pread( a0, (void *)a1, a2, a3 ) ); break;
+    case 18:  LNX_RET( pwrite( a0, (const void *)a1, a2, a3 ) ); break;
+    case 28:  ret = 0; break;                          /* madvise: hint only */
+    case 32:  LNX_RET( dup( a0 ) ); break;
+    case 39:  ret = getpid(); break;
+    case 62:  /* kill(pid, sig): pid semantics match; signal numbers differ */
+        if ((fl = linux_signo( a1 )) == -1) { ret = -22; break; }   /* EINVAL */
+        /* Linux kills a ptrace-stopped child at once; FreeBSD keeps SIGKILL
+         * queued until the tracer resumes it and waitpid() hangs (EAC's
+         * TRACEME child, PLAN 41).  PT_KILL kills it now when we trace it. */
+        if (fl == SIGKILL && a0 > 0 && ptrace( PT_KILL, (pid_t)a0, NULL, 0 ) == 0) { ret = 0; break; }
+        LNX_RET( kill( (pid_t)a0, fl ) );
+        break;
+    case 72:  /* fcntl */
+        if ((fl = linux_fcntl_cmd( a1 )) == -1) { ret = -22; break; }
+        if (fl == F_GETFL) { LNX_RET( fcntl( a0, fl ) ); break; }  /* only O_ACCMODE bits match */
+        LNX_RET( fcntl( a0, fl, (fl == F_SETFL) ? linux_oflags( a2 ) : (int)a2 ) );
+        break;
+    case 77:  LNX_RET( ftruncate( a0, a1 ) ); break;
+    /* file name calls (PLAN 80: EAC's launcher unlinks /tmp/eac_wine_pid_<pid>
+     * after reading it; unlink was "unimplemented Linux syscall 87") */
+    case 82:  LNX_RET( rename( (const char *)a0, (const char *)a1 ) ); break;
+    case 83:  LNX_RET( mkdir( (const char *)a0, (mode_t)a1 ) ); break;
+    case 84:  LNX_RET( rmdir( (const char *)a0 ) ); break;
+    case 87:  LNX_RET( unlink( (const char *)a0 ) ); break;
+    case 263: /* unlinkat: Linux AT_REMOVEDIR 0x200 = FreeBSD AT_REMOVEDIR 0x800 */
+        LNX_RET( unlinkat( a0 == -100 ? AT_FDCWD : (int)a0, (const char *)a1, (a2 & 0x200) ? AT_REMOVEDIR : 0 ) );
+        break;
+    case 89:  path = (const char *)a0;
+        if (!linux_readlink_proc( path, (char *)a1, a2, &ret )) LNX_RET( readlink( path, (char *)a1, a2 ) );
+        break;
+    case 186: { long tid; thr_self( &tid ); ret = tid; break; }   /* gettid */
+    case 257: /* openat */
+        path = (const char *)a1;
+        if (!linux_open_proc( path, a2, &ret ))
+            LNX_RET( openat( a0 == -100 ? AT_FDCWD : (int)a0, path, linux_oflags( a2 ), (int)a3 ) );
+        break;
+    case 262: /* newfstatat */
+        path = (const char *)a1;
+        if (path[0] == '/' && linux_stat_virtual( path, (struct linux_stat *)a2, &ret, (a3 & 0x100) != 0 )) break;
+        if (fstatat( a0 == -100 ? AT_FDCWD : (int)a0, path, &st, linux_at_flags( a3 ) ) == -1)
+            ret = -linux_errno( errno );
+        else { to_linux_stat( &st, (struct linux_stat *)a2 ); ret = 0; }
+        break;
+    case 267: path = (const char *)a1;
+        if (!linux_readlink_proc( path, (char *)a2, a3, &ret ))
+            LNX_RET( readlinkat( a0 == -100 ? AT_FDCWD : (int)a0, path, (char *)a2, a3 ) );
+        break;
+    case 319: /* memfd_create: MFD_CLOEXEC 1 and MFD_ALLOW_SEALING 2 are the same */
+        LNX_RET( memfd_create( (const char *)a0, a1 & 3 ) );
+        /* FreeBSD drops the name; the stand-in keeps it for readlink of
+         * /proc/self/fd/N and /proc/self/maps (PLAN 87: EAC's bootstrapper
+         * creates the in-game module's memfd this way, and Linux shows
+         * "/memfd:<name> (deleted)" for it) */
+        if (ret >= 0 && eac_note_shm_fn) eac_note_shm_fn( (int)ret, (const char *)a0, NULL, 0 );
+        break;
+    case 310: /* process_vm_readv(pid, local_iov, liovcnt, remote_iov, riovcnt, flags) */
+    case 311: /* process_vm_writev: same arguments */
+        ret = linux_process_vm( nr == 311, (pid_t)a0, (const struct iovec *)a1, a2,
+                                (const struct iovec *)a3, a4 );
+        break;
+    default:
+        if (linux_syscall_more( nr, a0, a1, a2, a3, &ret, &path )) break;
+        WARN_(seh)( "unimplemented Linux syscall %ld (%#lx, %#lx, %#lx, %#lx, %#lx, %#lx) at %#lx\n",
+                    nr, a0, a1, a2, a3, a4, a5, (long)RIP_sig(uc) );
+        ret = -LNX_ENOSYS;
+        break;
+    }
+#undef LNX_RET
+    TRACE_(seh)( "Linux syscall %ld (%#lx, %#lx, %#lx, %#lx, %#lx, %#lx) = %#lx%s%s\n",
+                 nr, a0, a1, a2, a3, a4, a5, ret, path ? " path " : "", path ? debugstr_a( path ) : "" );
+    RAX_sig(uc) = ret;
+    RCX_sig(uc) = RIP_sig(uc);
+    R11_sig(uc) = EFL_sig(uc);
+    errno = saved_errno;
+}
+#endif /* __FreeBSD__ */
+
+#if defined(__APPLE__) || defined(__linux__) || defined(__FreeBSD__)
 /**********************************************************************
  *		sigsys_handler
  *
  * Handler for SIGSYS, signals that a non-existent system call was invoked.
  * On Mac, this is only called on macOS 14 Sonoma and later.
  */
+#ifdef __FreeBSD__
+/* The EAC libc stand-in's SIGSYS handler for threads Wine did not create
+ * (set in eac_libc_load, below). */
+static void (*eac_foreign_sigsys)( int, siginfo_t *, void * );
+#endif
+
 static void sigsys_handler( int signal, siginfo_t *siginfo, void *sigcontext )
 {
     extern const void *__wine_syscall_dispatcher_prolog_end_ptr;
-    ucontext_t *ucontext = init_handler( sigcontext );
+    ucontext_t *ucontext;
 
+#ifdef __FreeBSD__
+    {
+        /* Threads Wine did not create have no TEB (GSBASE 0): EAC's Linux
+         * module starts its own pthreads in the game process before Wine
+         * runs there (PLAN 70).  init_handler()/get_syscall_frame() would
+         * read the TEB through a NULL GSBASE and crash (si_addr 0x340, then
+         * again in segv_handler).  The stand-in handles those threads'
+         * syscalls (Linux ones from the module, FreeBSD ones from
+         * libraries), as it did before Wine started. */
+        void *gs = NULL;
+        amd64_get_gsbase( &gs );
+        if (!gs)
+        {
+            if (eac_foreign_sigsys && siginfo->si_code == WINESUD_SI_CODE)
+                eac_foreign_sigsys( signal, siginfo, sigcontext );
+            else if (siginfo->si_code == WINESUD_SI_CODE)
+            {
+                /* nobody to emulate for this thread: let it make FreeBSD syscalls */
+                ioctl( winesud_fd, WINESUD_IOC_OFF );
+                RIP_sig( (ucontext_t *)sigcontext ) -= 2;
+            }
+            return;
+        }
+    }
+#endif
+    ucontext = init_handler( sigcontext );
+
 #ifdef __linux__
     if (!syscall_dispatch_enabled)
     {
@@ -2897,6 +4295,32 @@ static void sigsys_handler( int signal, siginfo_t *sig
         RIP_sig(ucontext) -= 2;
         return;
     }
+#elif defined(__FreeBSD__)
+    if (siginfo->si_code != WINESUD_SI_CODE)
+    {
+        /* Not from winesud: FreeBSD itself rejected an unknown syscall number
+         * and already returned ENOSYS.  Let the caller see that error. */
+        WARN_(seh)( "SIGSYS not from winesud (si_code %d), continuing\n", siginfo->si_code );
+        leave_handler( ucontext );
+        return;
+    }
+    if (!syscall_dispatch_enabled)
+    {
+        ioctl( winesud_fd, WINESUD_IOC_OFF );
+        RIP_sig(ucontext) -= 2;  /* retry the syscall */
+        return;
+    }
+    if (hack_native_syscalls && ((RIP_sig(ucontext) >> 32) > 0x7000 ||
+                                 is_linux_syscall_rip( RIP_sig(ucontext) )))
+    {
+        /* Same address test as the Linux branch above: a Linux syscall from
+         * Proton-aware code (EAC).  Plus code of Linux objects loaded through
+         * the EAC libc stand-in, which FreeBSD maps at ordinary addresses.
+         * Emulate it instead of treating it as NT. */
+        linux_syscall_emulate( ucontext );
+        leave_handler( ucontext );
+        return;
+    }
 #endif
 
     handle_syscall_opcode( ucontext );
@@ -2924,6 +4348,16 @@ void ldt_set_entry( WORD sel, LDT_ENTRY entry )
     if ((ret = modify_ldt( &ldt_info ))) ERR( "modify_ldt failed %d\n", ret );
 #elif defined(__APPLE__)
     if (i386_set_ldt(sel >> 3, (union ldt_entry *)&entry, 1) < 0) perror("i386_set_ldt");
+#elif defined(__FreeBSD__)
+    struct i386_ldt_args p;
+    p.start = sel >> 3;
+    p.descs = (struct user_segment_descriptor *)&entry;
+    p.num   = 1;
+    if (sysarch(I386_SET_LDT, &p) == -1)
+    {
+        perror("i386_set_ldt");
+        exit(1);
+    }
 #else
     fprintf( stderr, "No LDT support on this platform\n" );
     exit(1);
@@ -3045,6 +4479,255 @@ static int libc_addr_cb( struct dl_phdr_info *info, si
 }
 #endif
 
+#ifdef __FreeBSD__
+static struct winesud_args winesud_template;  /* allowed ranges, shared by all threads */
+
+/* dl_iterate_phdr callback: add the code of the libraries that make
+ * FreeBSD syscalls on Wine's behalf, including inside signal delivery,
+ * before Wine's handler can flip the selector. */
+static int winesud_range_cb( struct dl_phdr_info *info, size_t info_size, void *arg )
+{
+    static const char * const names[] = { "libsys.so.", "libc.so.", "libthr.so.", "ld-elf.so.", "ntdll.so" };
+    const char *base = info->dlpi_name ? strrchr( info->dlpi_name, '/' ) : NULL;
+    uintptr_t lo = ~(uintptr_t)0, hi = 0;
+    unsigned int i;
+
+    base = base ? base + 1 : info->dlpi_name;
+    if (!base) return 0;
+    for (i = 0; i < ARRAY_SIZE(names); i++) if (!strncmp( base, names[i], strlen(names[i]) )) break;
+    if (i == ARRAY_SIZE(names)) return 0;
+
+    for (i = 0; i < info->dlpi_phnum; i++)
+    {
+        if (info->dlpi_phdr[i].p_type != PT_LOAD || !(info->dlpi_phdr[i].p_flags & PF_X)) continue;
+        lo = min( lo, info->dlpi_addr + info->dlpi_phdr[i].p_vaddr );
+        hi = max( hi, info->dlpi_addr + info->dlpi_phdr[i].p_vaddr + info->dlpi_phdr[i].p_memsz );
+    }
+    if (hi > lo && winesud_template.nranges < WINESUD_MAX_RANGES)
+    {
+        winesud_template.ranges[winesud_template.nranges].start = lo;
+        winesud_template.ranges[winesud_template.nranges].len = hi - lo;
+        winesud_template.nranges++;
+        TRACE_(seh)( "winesud: allowing %s %p-%p\n", base, (void *)lo, (void *)hi );
+    }
+    return 0;
+}
+
+/* EAC's Wine module loader finds dlopen() by scanning /proc/self/maps for
+ * a "libc.so" and reading its ELF symbols.  FreeBSD's libc.so.7 only has
+ * stub dlopen/dlsym, so load our stand-in <ntdll dir>/eac-glibc/libc.so.6
+ * (built from the port's files/eac-libc.c) when Proton turns on native
+ * syscalls for EAC, and hide libc.so.7 in the fake maps
+ * (linux_proc_maps_fd).  Runs at process start, not in a signal handler. */
+/* Code of Linux objects loaded through the stand-in's dlopen (EAC's Linux
+ * module).  Their raw syscalls use Linux numbers but come from ordinary
+ * FreeBSD library addresses, below the 0x7001'0000'0000 test of the Linux
+ * hack.  Filled by the stand-in through eac_hooks; read in sigsys_handler. */
+#define MAX_LINUX_RANGES 64
+static struct { uintptr_t start, end; } linux_ranges[MAX_LINUX_RANGES];
+static volatile int linux_range_count;
+/* Set while the stand-in's dlopen runs on this thread (module init code). */
+static __thread int linux_loading;
+
+static void eac_hook_loading( int on )
+{
+    linux_loading = on;
+}
+
+static void eac_hook_add_range( uintptr_t start, uintptr_t end )
+{
+    int i = __atomic_load_n( &linux_range_count, __ATOMIC_ACQUIRE );
+
+    if (i >= MAX_LINUX_RANGES) { WARN_(seh)( "too many Linux code ranges\n" ); return; }
+    linux_ranges[i].start = start;
+    linux_ranges[i].end = end;
+    __atomic_store_n( &linux_range_count, i + 1, __ATOMIC_RELEASE );   /* publish after filling */
+    TRACE_(seh)( "Linux code range %p-%p\n", (void *)start, (void *)end );
+}
+
+/* Is a syscall at rip a Linux syscall from a loaded Linux object? */
+static int is_linux_syscall_rip( uintptr_t rip )
+{
+    int i, n = __atomic_load_n( &linux_range_count, __ATOMIC_ACQUIRE );
+
+    if (linux_loading) return 1;
+    for (i = 0; i < n; i++)
+        if (rip >= linux_ranges[i].start && rip < linux_ranges[i].end) return 1;
+    return 0;
+}
+
+/* Diagnostics (PLAN 75): which functions EAC's module has patched.  A hook
+ * is a jmp (e9 rel32 / ff 25 / 48 b8 .. ff e0) written over a function's
+ * first bytes.  Logged once when Wine starts in the game and again when
+ * eossdk-win64-shipping.dll is mapped (virtual.c). */
+static void *eac_standin_handle;
+/* The stand-in's glibc-style .dynamic rewrite for Wine's objects (PLAN 77):
+ * EAC's Linux module looks up symbols in Wine's unix libraries itself and
+ * expects absolute .dynamic pointers, as glibc leaves them. */
+static void (*eac_fix_dynamic_all)(void);
+void eac_after_dlopen(void)
+{
+    if (eac_fix_dynamic_all) eac_fix_dynamic_all();
+}
+static void eac_dump_one( const char *what, const unsigned char *p )
+{
+    if (!p) { TRACE_(seh)( "eac hooks: %-28s (not found)\n", what ); return; }
+    TRACE_(seh)( "eac hooks: %-28s %p: %02x %02x %02x %02x %02x %02x %02x %02x%s\n", what, p,
+                 p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
+                 (p[0] == 0xe9 || (p[0] == 0xff && p[1] == 0x25) || (p[0] == 0x48 && p[1] == 0xb8) ||
+                  (p[0] == 0x90 && p[1] == 0xe9)) ? "  <- patched (jmp)" : "" );
+}
+/* Every patched byte range in the executable segments of every loaded file
+ * (PLAN 76): x86-64 PIC code carries no relocations, so any difference
+ * between memory and the file is a patch (EAC's hooks).  Reported with the
+ * nearest symbol.  Diagnostics only (+seh). */
+static int eac_scan_cb( struct dl_phdr_info *info, size_t size, void *arg )
+{
+    static unsigned char buf[65536];
+    int fd, i, shown = 0;
+
+    if (!info->dlpi_name || info->dlpi_name[0] != '/') return 0;
+    if ((fd = open( info->dlpi_name, O_RDONLY | O_CLOEXEC )) == -1) return 0;
+    for (i = 0; i < info->dlpi_phnum; i++)
+    {
+        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
+        size_t done;
+        if (ph->p_type != PT_LOAD || !(ph->p_flags & PF_X)) continue;
+        for (done = 0; done < ph->p_filesz; )
+        {
+            size_t n = min( sizeof(buf), ph->p_filesz - done ), k;
+            const unsigned char *mem = (const unsigned char *)(info->dlpi_addr + ph->p_vaddr + done);
+            if (pread( fd, buf, n, ph->p_offset + done ) != (ssize_t)n) break;
+            for (k = 0; k < n; k++)
+            {
+                size_t end;
+                Dl_info di;
+                if (mem[k] == buf[k]) continue;
+                for (end = k; end < n && end < k + 32 && mem[end] != buf[end]; end++) ;
+                if (shown++ < 16)
+                {
+                    memset( &di, 0, sizeof(di) );
+                    dladdr( mem + k, &di );
+                    TRACE_(seh)( "eac patch: %s+%#lx (%s+%#lx) %zu bytes now %02x %02x %02x %02x %02x %02x\n",
+                                 info->dlpi_name, (unsigned long)(ph->p_vaddr + done + k),
+                                 di.dli_sname ? di.dli_sname : "?",
+                                 di.dli_saddr ? (unsigned long)(mem + k - (const unsigned char *)di.dli_saddr) : 0UL,
+                                 end - k, mem[k], mem[k + 1], mem[k + 2], mem[k + 3], mem[k + 4], mem[k + 5] );
+                }
+                k = end;
+            }
+            done += n;
+        }
+    }
+    if (shown > 16) TRACE_(seh)( "eac patch: %s: %d patched ranges in all\n", info->dlpi_name, shown );
+    close( fd );
+    return 0;
+}
+
+void eac_dump_hooks( const char *when )
+{
+    static const char * const standin_syms[] = { "mmap", "mmap64", "pread", "mprotect", "munmap", "dlopen", "dlsym",
+                                                 "dl_iterate_phdr", "dladdr", "open", "fopen", "pthread_create" };
+    static const char * const libc_syms[] = { "mmap", "mprotect", "munmap", "dlopen", "dlsym", "pread" };
+    unsigned int i;
+    char name[64];
+
+    if (!TRACE_ON(seh)) return;                      /* diagnostics only */
+    TRACE_(seh)( "eac hooks: --- %s ---\n", when );
+    for (i = 0; eac_standin_handle && i < ARRAY_SIZE(standin_syms); i++)
+    {
+        snprintf( name, sizeof(name), "stand-in %s@GLIBC_2.2.5", standin_syms[i] );
+        eac_dump_one( name, dlvsym( eac_standin_handle, standin_syms[i], "GLIBC_2.2.5" ) );
+    }
+    for (i = 0; i < ARRAY_SIZE(libc_syms); i++)
+    {
+        snprintf( name, sizeof(name), "FreeBSD %s", libc_syms[i] );
+        eac_dump_one( name, dlsym( RTLD_DEFAULT, libc_syms[i] ) );
+    }
+    eac_dump_one( "rtld r_debug_state", dlvsym( RTLD_DEFAULT, "r_debug_state", "FBSD_1.0" ) );
+    TRACE_(seh)( "eac patch: scanning code of all loaded files (%s)\n", when );
+    dl_iterate_phdr( eac_scan_cb, NULL );
+    TRACE_(seh)( "eac patch: scan done\n" );
+}
+
+static void eac_libc_load(void)
+{
+    static const struct { void (*loading)(int); void (*add_range)(uintptr_t, uintptr_t); }
+        hooks = { eac_hook_loading, eac_hook_add_range };
+    const char *env = getenv( "WINE_HACK_NATIVE_SYSCALLS" );
+    char path[PATH_MAX], *slash;
+    void (*set_hooks)(const void *);
+    Dl_info info;
+    void *handle;
+
+    if (!env || *env != '1') return;
+    if (!dladdr( (void *)eac_libc_load, &info ) || !info.dli_fname) return;
+    snprintf( path, sizeof(path), "%s", info.dli_fname );
+    if (!(slash = strrchr( path, '/' ))) return;
+    /* First libeac-netfix.so, RTLD_GLOBAL: setsockopt/getsockopt@GLIBC_2.2.5
+     * for Linux code, covering options libc6-shim aborts on (Linux
+     * SO_RCVTIMEO killed EAC).  Global so it is found before the shim. */
+    snprintf( slash, path + sizeof(path) - slash, "/eac-glibc/libeac-netfix.so" );
+    if (!dlopen( path, RTLD_NOW | RTLD_GLOBAL ))
+        WARN_(seh)( "EAC socket-option fix not loaded: %s\n", dlerror() );
+    else
+        TRACE_(seh)( "loaded %s\n", path );
+    snprintf( slash, path + sizeof(path) - slash, "/eac-glibc/libc.so.6" );
+    if (!(handle = dlopen( path, RTLD_NOW | RTLD_LOCAL )))
+        WARN_(seh)( "EAC libc stand-in not loaded: %s\n", dlerror() );
+    else
+    {
+        TRACE_(seh)( "loaded EAC libc stand-in %s\n", path );
+        if ((set_hooks = (void (*)(const void *))dlsym( handle, "eac_set_hooks" ))) set_hooks( &hooks );
+        else WARN_(seh)( "EAC libc stand-in has no eac_set_hooks\n" );
+        if (!(eac_foreign_sigsys = (void (*)( int, siginfo_t *, void * ))dlsym( handle, "eac_child_sigsys" )))
+            WARN_(seh)( "EAC libc stand-in has no eac_child_sigsys\n" );
+        eac_fd_link = (int (*)( const char *, char *, size_t, long * ))dlsym( handle, "eac_fd_link" );
+        eac_proc_maps_fd = (long (*)( int, long ))dlsym( handle, "eac_proc_maps_fd" );
+        {
+            /* PE file mappings through the stand-in's mmap, where EAC hooks it (PLAN 74) */
+            void *m = dlvsym( handle, "mmap", "GLIBC_2.2.5" );
+            if (m) virtual_set_eac_mmap( m );
+            eac_note_shm_fn = (void (*)( int, const char *, void *, size_t ))dlsym( handle, "eac_note_shm" );
+            virtual_set_eac_note_shm( (void *)eac_note_shm_fn );
+            virtual_set_eac_pread( dlvsym( handle, "pread", "GLIBC_2.2.5" ), dlvsym( handle, "mprotect", "GLIBC_2.2.5" ) );
+            TRACE_(seh)( "PE file mappings via the stand-in's mmap@GLIBC_2.2.5 %p\n", m );
+            eac_standin_handle = handle;
+            if ((eac_fix_dynamic_all = (void (*)(void))dlsym( handle, "eac_fix_dynamic_all" )))
+            {
+                eac_fix_dynamic_all();   /* ntdll.so, win32u.so, the loader, ... */
+                TRACE_(seh)( "glibc-style .dynamic set for Wine's objects\n" );
+            }
+            eac_dump_hooks( "at Wine start" );
+        }
+    }
+}
+
+/* Open /dev/winesud and collect the allowed ranges, once per process. */
+static void winesud_init(void)
+{
+    if (!syscall_dispatch_enabled) return;
+    if ((winesud_fd = open( "/dev/winesud", O_RDWR | O_CLOEXEC )) == -1)
+    {
+        WARN_(seh)( "no /dev/winesud (kldload winesud): raw syscalls in Windows code will not be caught\n" );
+        syscall_dispatch_enabled = FALSE;
+        return;
+    }
+    dl_iterate_phdr( winesud_range_cb, NULL );
+    eac_libc_load();
+}
+
+/* Turn dispatch on for the calling thread, with its own selector byte. */
+static void winesud_enable_thread( struct amd64_thread_data *thread_data )
+{
+    struct winesud_args args = winesud_template;
+
+    args.selector = (ULONG_PTR)&thread_data->syscall_dispatch;
+    if (ioctl( winesud_fd, WINESUD_IOC_ON, &args ) == -1)
+        WARN_(seh)( "winesud: could not enable syscall dispatch\n" );
+}
+#endif
+
 /**********************************************************************
  *		signal_init_process
  */
@@ -3074,6 +4757,8 @@ void signal_init_process(void)
         fs32_sel = alloc_fs_sel( -1, wow_teb );
 #elif defined(__APPLE__)
         cs32_sel = ldt_alloc_entry( ldt_make_cs32_entry() );
+#elif defined(__FreeBSD__)
+        cs32_sel = GSEL(GUCODE32_SEL, SEL_UPL);
 #endif
     }
 
@@ -3098,10 +4783,24 @@ void signal_init_process(void)
     if (sigaction( SIGSEGV, &sig_act, NULL ) == -1) goto error;
     if (sigaction( SIGILL, &sig_act, NULL ) == -1) goto error;
     if (sigaction( SIGBUS, &sig_act, NULL ) == -1) goto error;
-#if defined(__APPLE__) || defined(__linux__)
+#if defined(__APPLE__) || defined(__linux__) || defined(__FreeBSD__)
     sig_act.sa_sigaction = sigsys_handler;
+#ifdef __FreeBSD__
+    /* Straight to the kernel, not through libthr's sigaction(): libthr
+     * installs every handler with all signals masked.  A raw NT syscall made
+     * with the trap flag set (EAC's anti-debug probe) gets winesud's SIGSYS
+     * frame, then amd64_syscall() posts TRAP_TRACE for the same syscall;
+     * with SIGTRAP masked by that frame, trapsignal() + kern.forcesigexit
+     * reset SIGTRAP to SIG_DFL and kill the process.  With Wine's own mask
+     * (server_block_set, no SIGTRAP) the trap is delivered on top of the
+     * SIGSYS frame and trap_handler ignores it (rip at sigcode).  Safe
+     * without libthr's wrapper: SIGSYS from winesud is synchronous, raised by
+     * a syscall instruction in Windows code, never inside libthr. */
+    if (syscall( SYS_sigaction, SIGSYS, &sig_act, NULL ) == -1) goto error;
+#else
     if (sigaction( SIGSYS, &sig_act, NULL ) == -1) goto error;
 #endif
+#endif
 
 #ifdef __linux__
     if (syscall_dispatch_enabled)
@@ -3119,6 +4818,8 @@ void signal_init_process(void)
             syscall_dispatch_enabled = FALSE;
         }
     }
+#elif defined(__FreeBSD__)
+    winesud_init();
 #endif
 
     emulate_cpuid();
@@ -3131,7 +4832,11 @@ void set_thread_teb( TEB *teb )
 
 void set_thread_teb( TEB *teb )
 {
+#if defined __linux__
     arch_prctl( ARCH_SET_GS, teb );
+#elif defined (__FreeBSD__)
+    amd64_set_gsbase( teb );
+#endif
 }
 
 /***********************************************************************
@@ -3160,6 +4865,8 @@ __attribute__((used)) void init_syscall_frame( LPTHREA
         WARN_(seh)( "could not enable syscall user dispatch\n" );
 #elif defined (__FreeBSD__) || defined (__FreeBSD_kernel__)
     amd64_set_gsbase( teb );
+    amd64_get_fsbase( &thread_data->pthread_teb );
+    if (syscall_dispatch_enabled) winesud_enable_thread( thread_data );
 #elif defined(__NetBSD__)
     sysarch( X86_64_SET_GSBASE, &teb );
 #elif defined (__APPLE__)
@@ -3235,6 +4942,33 @@ __attribute__((used)) void init_syscall_frame( LPTHREA
         frame->rip = (ULONG64)callback;
     }
 
+#ifdef __FreeBSD__
+    {
+        /* A Windows thread runs with no signals blocked.  Under Easy
+         * Anti-Cheat the game process is exec'd by EAC's forked child and
+         * inherits that child's mask, which on FreeBSD has every signal
+         * blocked.  A blocked SIGSEGV/SIGTRAP/SIGBUS is not delivered: the
+         * kernel kills the process instead (kern.forcesigexit), so the
+         * first exception the game raises on purpose ends it.  Start every
+         * thread with an empty mask, as on a normal launch. */
+        sigset_t cur, unexpected;
+        unsigned int i, n = 0;
+
+        pthread_sigmask( SIG_SETMASK, NULL, &cur );
+        unexpected = cur;
+        for (i = 1; i < _SIG_MAXSIG; i++)
+            if (sigismember( &server_block_set, i )) sigdelset( &unexpected, i );
+        for (i = 1; i < _SIG_MAXSIG; i++) if (sigismember( &unexpected, i )) n++;
+        if (n)
+        {
+            sigset_t empty;
+            WARN_(seh)( "thread %04x started with %u extra signals blocked (SIGSEGV %d, SIGTRAP %d); unblocking\n",
+                        (int)GetCurrentThreadId(), n, sigismember( &cur, SIGSEGV ), sigismember( &cur, SIGTRAP ) );
+            sigemptyset( &empty );
+            pthread_sigmask( SIG_SETMASK, &empty, NULL );
+        }
+    }
+#endif
     pthread_sigmask( SIG_UNBLOCK, &server_block_set, NULL );
 }
 
@@ -3387,6 +5121,29 @@ __ASM_GLOBAL_FUNC( __wine_syscall_dispatcher,
                    "syscall\n\t"
                    "leaq -0x98(%rbp),%rcx\n"
                    "2:\n\t"
+#elif defined(__FreeBSD__)
+                   "movb $0,0x340(%r13)\n\t"       /* amd64_thread_data()->syscall_dispatch */
+                   "movq 0x320(%r13),%rsi\n\t"     /* amd64_thread_data()->pthread_teb */
+                   "testq %rsi,%rsi\n\t"
+                   "jz 2f\n\t"
+                   "cmpb $0,0x7ffe028a\n\t"        /* user_shared_data->ProcessorFeatures[PF_RDWRFSGSBASE_AVAILABLE] */
+                   "jz 1f\n\t"
+                   "wrfsbase %rsi\n\t"
+                   "jmp 2f\n"
+                   "1:\n\t"
+                   "pushq %r8\n\t"
+                   "pushq %r9\n\t"
+                   "pushq %r10\n\t"
+                   "pushq %r11\n\t"
+                   "movq $0xa5,%rax\n\t"           /* sysarch */
+                   "movq $0x81,%rdi\n\t"           /* AMD64_SET_FSBASE */
+                   "syscall\n\t"
+                   "popq %r11\n\t"
+                   "popq %r10\n\t"
+                   "popq %r9\n\t"
+                   "popq %r8\n\t"
+                   "leaq -0x98(%rbp),%rcx\n"
+                   "2:\n\t"
 #elif defined __APPLE__
                    "movq 0x320(%r13),%rdi\n\t"     /* amd64_thread_data()->pthread_teb */
                    "xorl %esi,%esi\n\t"
@@ -3441,6 +5198,16 @@ __ASM_GLOBAL_FUNC( __wine_syscall_dispatcher,
                    "jz 1f\n\t"
                    "movw %dx,%fs\n"
                    "1:\n\t"
+#elif defined(__FreeBSD__)
+                   "movb $1,0x340(%r13)\n\t"       /* amd64_thread_data()->syscall_dispatch */
+                   "movw 0x338(%r13),%dx\n"        /* amd64_thread_data()->fs */
+                   "testw %dx,%dx\n\t"
+                   "jz 1f\n\t"
+                   "movw %dx,%fs\n"
+                   /* reset %ss (after sysret) for AMD */
+                   "movw $0x3b,%dx\n\t"           /* GSEL(GUDATA_SEL, SEL_UPL) */
+                   "movw %dx,%ss\n\t"
+                   "1:\n\t"
 #elif defined __APPLE__
                    "movq %rax,%r8\n\t"
                    "movq %rcx,%rdx\n\t"
@@ -3678,6 +5445,28 @@ __ASM_GLOBAL_FUNC( __wine_unix_call_dispatcher,
                    "mov $158,%eax\n\t"             /* SYS_arch_prctl */
                    "syscall\n\t"
                    "2:\n\t"
+#elif defined(__FreeBSD__)
+                   "movb $0,0x340(%r13)\n\t"       /* amd64_thread_data()->syscall_dispatch */
+                   "movq 0x320(%r13),%rsi\n\t"     /* amd64_thread_data()->pthread_teb */
+                   "testq %rsi,%rsi\n\t"
+                   "jz 2f\n\t"
+                   "cmpb $0,0x7ffe028a\n\t"        /* user_shared_data->ProcessorFeatures[PF_RDWRFSGSBASE_AVAILABLE] */
+                   "jz 1f\n\t"
+                   "wrfsbase %rsi\n\t"
+                   "jmp 2f\n"
+                   "1:\n\t"
+                   "pushq %r8\n\t"
+                   "pushq %r9\n\t"
+                   "pushq %r10\n\t"
+                   "pushq %r11\n\t"
+                   "movq $0xa5,%rax\n\t"           /* sysarch */
+                   "movq $0x81,%rdi\n\t"           /* AMD64_SET_FSBASE */
+                   "syscall\n\t"
+                   "popq %r11\n\t"
+                   "popq %r10\n\t"
+                   "popq %r9\n\t"
+                   "popq %r8\n\t"
+                   "2:\n\t"
 #elif defined __APPLE__
                    "movq 0x320(%r13),%rdi\n\t"     /* amd64_thread_data()->pthread_teb */
                    "xorl %esi,%esi\n\t"
@@ -3710,6 +5499,16 @@ __ASM_GLOBAL_FUNC( __wine_unix_call_dispatcher,
                    "testw %dx,%dx\n\t"
                    "jz 1f\n\t"
                    "movw %dx,%fs\n"
+                   "1:\n\t"
+#elif defined(__FreeBSD__)
+                   "movb $1,0x340(%r13)\n\t"       /* amd64_thread_data()->syscall_dispatch */
+                   "movw 0x338(%r13),%dx\n"        /* amd64_thread_data()->fs */
+                   "testw %dx,%dx\n\t"
+                   "jz 1f\n\t"
+                   "movw %dx,%fs\n"
+                   /* reset %ss (after sysret) for AMD */
+                   "movw $0x3b,%dx\n\t"           /* GSEL(GUDATA_SEL, SEL_UPL) */
+                   "movw %dx,%ss\n\t"
                    "1:\n\t"
 #elif defined __APPLE__
                    "movq %rax,%rdx\n\t"
