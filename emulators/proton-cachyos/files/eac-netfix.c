/*
 * eac-netfix.c: setsockopt/getsockopt for Linux code running in a native
 * FreeBSD Wine process, filling a gap in libc6-shim.
 *
 * Installed as <ntdll.so dir>/eac-glibc/libeac-netfix.so and loaded with
 * RTLD_GLOBAL by Wine's ntdll (eac_libc_load in signal_x86_64.c) when
 * WINE_HACK_NATIVE_SYSCALLS=1, i.e. for Easy Anti-Cheat.
 *
 * Why: EAC's Linux module calls setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO=20,
 * ...).  libc6-shim's setsockopt has no mapping for Linux SO_RCVTIMEO and
 * calls abort() ("linux_to_native_so_opt: Unknown linux so option: 20"),
 * which killed the EAC bootstrapper ("Launch Error: 256").
 *
 * How it stays out of FreeBSD code: both functions are defined only under
 * the symbol version GLIBC_2.2.5 (eac-netfix.map).  Linux objects ask for
 * setsockopt@GLIBC_2.2.5; FreeBSD objects ask for setsockopt@FBSD_1.0 and
 * never bind here.  Being RTLD_GLOBAL and loaded before EAC's module, we
 * are found before libc6-shim's definition of the same version.
 *
 * SOL_SOCKET options are translated here and passed straight to FreeBSD
 * (none of them need struct conversion on amd64: int, struct linger and
 * struct timeval have the same layout).  Other levels (IPPROTO_TCP, ...)
 * go on to libc6-shim's own setsockopt/getsockopt.
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/sysctl.h>
#include <dlfcn.h>
#include <errno.h>
#include <stddef.h>
#include <unistd.h>

#define EXPORT __attribute__((visibility("default")))

/* Export eac_* as setsockopt/getsockopt with version GLIBC_2.2.5 only. */
__asm__(".symver eac_setsockopt,setsockopt@@GLIBC_2.2.5");
__asm__(".symver eac_getsockopt,getsockopt@@GLIBC_2.2.5");

#define LINUX_SOL_SOCKET 1

/* Linux SOL_SOCKET option -> FreeBSD option; 0 = accept and ignore
 * (Linux-only tuning with no FreeBSD meaning); -1 = unknown. */
static int bsd_so_opt(int linux_opt)
{
    switch (linux_opt)
    {
    case 1:  return SO_DEBUG;
    case 2:  return SO_REUSEADDR;
    case 3:  return SO_TYPE;
    case 4:  return SO_ERROR;
    case 5:  return SO_DONTROUTE;
    case 6:  return SO_BROADCAST;
    case 7:  return SO_SNDBUF;
    case 8:  return SO_RCVBUF;
    case 9:  return SO_KEEPALIVE;
    case 10: return SO_OOBINLINE;
    case 13: return SO_LINGER;
    case 15: return SO_REUSEPORT;
    case 18: return SO_RCVLOWAT;
    case 19: return SO_SNDLOWAT;
    case 20: return SO_RCVTIMEO;      /* SO_RCVTIMEO_OLD: struct timeval */
    case 21: return SO_SNDTIMEO;      /* SO_SNDTIMEO_OLD */
    case 29: return SO_TIMESTAMP;
    case 30: return SO_ACCEPTCONN;
    case 32: return SO_SNDBUF;        /* SO_SNDBUFFORCE (needs CAP_NET_ADMIN on Linux) */
    case 33: return SO_RCVBUF;        /* SO_RCVBUFFORCE */
    case 38: return SO_PROTOCOL;
    case 39: return SO_DOMAIN;
    case 11:                          /* SO_NO_CHECK */
    case 12:                          /* SO_PRIORITY */
    case 16:                          /* SO_PASSCRED */
    case 36:                          /* SO_MARK */
    case 46:                          /* SO_BUSY_POLL */
    case 47:                          /* SO_MAX_PACING_RATE */
        return 0;
    default: return -1;
    }
}

typedef int (*setsockopt_fn)(int, int, int, const void *, socklen_t);
typedef int (*getsockopt_fn)(int, int, int, void *, socklen_t *);

/* libc6-shim's versions, for levels we do not handle. */
static void *next_sym(const char *name)
{
    return dlvsym(RTLD_NEXT, name, "GLIBC_2.2.5");
}

EXPORT int eac_setsockopt(int fd, int level, int opt, const void *val, socklen_t len)
{
    static setsockopt_fn next;
    int bsd;

    if (level == LINUX_SOL_SOCKET)
    {
        if ((bsd = bsd_so_opt(opt)) < 0) { errno = ENOPROTOOPT; return -1; }
        if (bsd == 0) return 0;
        /* the FreeBSD syscall itself: a plain setsockopt() call here could
         * bind to our own GLIBC_2.2.5 definition */
        return syscall(SYS_setsockopt, fd, SOL_SOCKET, bsd, val, len);
    }
    if (!next && !(next = (setsockopt_fn)next_sym("setsockopt"))) { errno = ENOSYS; return -1; }
    return next(fd, level, opt, val, len);
}

EXPORT int eac_getsockopt(int fd, int level, int opt, void *val, socklen_t *len)
{
    static getsockopt_fn next;
    int bsd;

    if (level == LINUX_SOL_SOCKET)
    {
        if ((bsd = bsd_so_opt(opt)) < 0) { errno = ENOPROTOOPT; return -1; }
        if (bsd == 0)
        {
            /* ignored option: report 0 */
            if (val && len && *len >= sizeof(int)) { *(int *)val = 0; *len = sizeof(int); }
            return 0;
        }
        return syscall(SYS_getsockopt, fd, SOL_SOCKET, bsd, val, len);
    }
    if (!next && !(next = (getsockopt_fn)next_sym("getsockopt"))) { errno = ENOSYS; return -1; }
    return next(fd, level, opt, val, len);
}

/*
 * sysconf/__sysconf@GLIBC_2.2.5: libc6-shim aborts on names it does not
 * know ("shim_sysconf_impl(4) is not implemented" = Linux _SC_OPEN_MAX),
 * which killed EAC's module right after it read /proc/self/maps
 * (Helldivers 2, EAC error 210 "Unexpected error. (#1)", PLAN 39).
 *
 * Linux _SC_* numbers (glibc bits/confname.h, an enum) differ from
 * FreeBSD's, so known names are translated and answered by FreeBSD's own
 * sysconf.  _SC_CLK_TCK goes on to libc6-shim (it must agree with the
 * shim's times()).  Any other name gets -1/EINVAL, glibc's answer for a
 * name it does not know, never an abort.
 */
__asm__(".symver eac_sysconf,sysconf@@GLIBC_2.2.5");
__asm__(".symver eac___sysconf,__sysconf@GLIBC_2.2.5");

/* Linux _SC_ value -> FreeBSD _SC_ value, -1 if not translated here. */
static int bsd_sc_name(int linux_name)
{
    switch (linux_name)
    {
    case 0:   return _SC_ARG_MAX;
    case 1:   return _SC_CHILD_MAX;
    case 3:   return _SC_NGROUPS_MAX;
    case 4:   return _SC_OPEN_MAX;           /* RLIMIT_NOFILE soft limit on both */
    case 5:   return _SC_STREAM_MAX;
    case 6:   return _SC_TZNAME_MAX;
    case 29:  return _SC_VERSION;
    case 30:  return _SC_PAGESIZE;
    case 43:  return _SC_LINE_MAX;
    case 60:  return _SC_IOV_MAX;
    case 69:  return _SC_GETGR_R_SIZE_MAX;
    case 70:  return _SC_GETPW_R_SIZE_MAX;
    case 71:  return _SC_LOGIN_NAME_MAX;
    case 72:  return _SC_TTY_NAME_MAX;
    case 75:  return _SC_THREAD_STACK_MIN;
    case 83:  return _SC_NPROCESSORS_CONF;
    case 84:  return _SC_NPROCESSORS_ONLN;
    case 85:  return _SC_PHYS_PAGES;
    case 149: return _SC_MONOTONIC_CLOCK;
    case 173: return _SC_SYMLOOP_MAX;
    case 180: return _SC_HOST_NAME_MAX;
    default:  return -1;
    }
}

typedef long (*sysconf_fn)(int);

/* FreeBSD libc's sysconf.  Not a plain sysconf() call: inside this
 * library that name binds to our own GLIBC_2.2.5 definition. */
static sysconf_fn bsd_sysconf(void)
{
    static sysconf_fn fn;
    void *libc;

    if (!fn && (libc = dlopen("libc.so.7", RTLD_LAZY | RTLD_NOLOAD)))
        fn = (sysconf_fn)dlvsym(libc, "sysconf", "FBSD_1.0");
    return fn;
}

EXPORT long eac_sysconf(int name)
{
    static sysconf_fn next;
    sysconf_fn bsd;
    int b;

    if (name == 86 && (bsd = bsd_sysconf()))     /* _SC_AVPHYS_PAGES: free pages */
    {
        unsigned int free_pages = 0;
        size_t len = sizeof(free_pages);
        if (sysctlbyname("vm.stats.vm.v_free_count", &free_pages, &len, NULL, 0) == 0) return free_pages;
    }
    if ((b = bsd_sc_name(name)) >= 0 && (bsd = bsd_sysconf())) return bsd(b);
    if (name == 2 && (next || (next = (sysconf_fn)next_sym("sysconf")))) return next(name);  /* CLK_TCK */
    errno = EINVAL;                              /* glibc's answer for an unknown name */
    return -1;
}

EXPORT long eac___sysconf(int name)
{
    return eac_sysconf(name);
}

/*
 * ptrace@GLIBC_2.2.5: libc6-shim has none ("shim_ptrace is not implemented"
 * + abort), which killed EAC's module right after it read /proc/self/maps
 * (Helldivers 2, EAC 210 "Unexpected error. (#1)" again, PLAN 40).
 *
 * The common Linux requests are mapped to FreeBSD ptrace(2) (Linux numbers
 * from <sys/ptrace.h> of glibc).  Words are 8 bytes on Linux, but FreeBSD
 * PT_READ_D/PT_WRITE_D move an int, so PEEK/POKE use PT_IO.  Requests with
 * no safe mapping fail with EIO instead of aborting.  Every call prints one
 * line on stderr (the Proton log) so the next run shows what EAC asked for.
 */
#include <sys/ptrace.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <machine/reg.h>

__asm__(".symver eac_ptrace,ptrace@@GLIBC_2.2.5");

/* Linux <-> FreeBSD signal numbers.  1-6, 8, 9, 11, 13-15 are equal on
 * both; this table holds the ones that differ (Linux number, FreeBSD
 * number).  libc6-shim maps only the equal ones and asserts on the rest
 * (its SIGSTOP/SIGCHLD/SIGUSR1... cases are commented out). */
static const struct { int lnx, bsd; } sig_map[] =
{
    { 7, SIGBUS }, { 10, SIGUSR1 }, { 12, SIGUSR2 }, { 17, SIGCHLD },
    { 18, SIGCONT }, { 19, SIGSTOP }, { 20, SIGTSTP }, { 21, SIGTTIN },
    { 22, SIGTTOU }, { 23, SIGURG }, { 24, SIGXCPU }, { 25, SIGXFSZ },
    { 26, SIGVTALRM }, { 27, SIGPROF }, { 28, SIGWINCH }, { 29, SIGIO },
    { 31, SIGSYS },
};

static int same_signo(int s)
{
    return (s >= 0 && s <= 6) || s == 8 || s == 9 || s == 11 || (s >= 13 && s <= 15);
}

/* Linux signal number -> FreeBSD, -1 if none. */
static int bsd_signo(long s)
{
    unsigned int i;
    if (same_signo((int)s)) return (int)s;
    for (i = 0; i < sizeof(sig_map) / sizeof(sig_map[0]); i++) if (sig_map[i].lnx == s) return sig_map[i].bsd;
    return -1;
}

/* FreeBSD signal number -> Linux (unknown ones pass through). */
static int linux_signo(int s)
{
    unsigned int i;
    if (same_signo(s)) return s;
    for (i = 0; i < sizeof(sig_map) / sizeof(sig_map[0]); i++) if (sig_map[i].bsd == s) return sig_map[i].lnx;
    return s;
}

/* FreeBSD ptrace(2) itself: a plain ptrace() here would bind to our own
 * GLIBC_2.2.5 definition. */
static long bsd_ptrace(int req, pid_t pid, void *addr, int data)
{
    return syscall(SYS_ptrace, req, pid, addr, data);
}

/* PTRACE_SETOPTIONS per traced pid (FreeBSD has no per-tracee options;
 * we only need TRACESYSGOOD, which changes the syscall-stop wait status). */
#define LNX_PTRACE_O_TRACESYSGOOD 1
static struct { pid_t pid; long opts; } trace_opts[16];

static void set_trace_opts(pid_t pid, long opts)
{
    unsigned int i, free_slot = 16;
    for (i = 0; i < 16; i++)
    {
        if (trace_opts[i].pid == pid) { trace_opts[i].opts = opts; return; }
        if (!trace_opts[i].pid && free_slot == 16) free_slot = i;
    }
    if (free_slot < 16) { trace_opts[free_slot].pid = pid; trace_opts[free_slot].opts = opts; }
}

static long get_trace_opts(pid_t pid)
{
    unsigned int i;
    for (i = 0; i < 16; i++) if (trace_opts[i].pid == pid) return trace_opts[i].opts;
    return 0;
}

/* Linux struct user_regs_struct (amd64), the PTRACE_GETREGS/SETREGS layout. */
struct linux_user_regs
{
    unsigned long r15, r14, r13, r12, rbp, rbx, r11, r10, r9, r8, rax, rcx, rdx, rsi, rdi,
                  orig_rax, rip, cs, eflags, rsp, ss, fs_base, gs_base, ds, es, fs, gs;
};

/* Is the stopped thread at a syscall entry/exit stop?  Sets *code to the
 * syscall number.  1 = entry, 2 = exit, 0 = not a syscall stop. */
static int syscall_stop(pid_t pid, long *code)
{
    struct ptrace_lwpinfo li;

    if (syscall(SYS_ptrace, PT_LWPINFO, pid, &li, (int)sizeof(li)) == -1) return 0;
    *code = li.pl_syscall_code;
    if (li.pl_flags & PL_FLAG_SCE) return 1;
    if (li.pl_flags & PL_FLAG_SCX) return 2;
    return 0;
}

/* FreeBSD struct reg -> Linux user_regs_struct.  orig_rax is the syscall
 * number at a syscall stop and -1 otherwise, and rax is -ENOSYS at a
 * syscall-entry stop, as on Linux.  fs/gs bases are not in struct reg. */
static long linux_getregs(pid_t pid, struct linux_user_regs *l)
{
    struct reg r;
    long code = -1;
    int stop;

    if (syscall(SYS_ptrace, PT_GETREGS, pid, &r, 0) == -1) return -1;
    stop = syscall_stop(pid, &code);
    memset(l, 0, sizeof(*l));
    l->r15 = r.r_r15; l->r14 = r.r_r14; l->r13 = r.r_r13; l->r12 = r.r_r12;
    l->rbp = r.r_rbp; l->rbx = r.r_rbx; l->r11 = r.r_r11; l->r10 = r.r_r10;
    l->r9 = r.r_r9; l->r8 = r.r_r8; l->rcx = r.r_rcx; l->rdx = r.r_rdx;
    l->rsi = r.r_rsi; l->rdi = r.r_rdi; l->rip = r.r_rip; l->cs = r.r_cs;
    l->eflags = r.r_rflags; l->rsp = r.r_rsp; l->ss = r.r_ss;
    l->ds = r.r_ds; l->es = r.r_es; l->fs = r.r_fs; l->gs = r.r_gs;
    l->orig_rax = stop ? (unsigned long)code : (unsigned long)-1;
    l->rax = (stop == 1) ? (unsigned long)-38 : r.r_rax;      /* -ENOSYS at entry */
    return 0;
}

/* Linux user_regs_struct -> FreeBSD (general registers only; segment
 * registers stay as the kernel has them, it rejects bad selectors). */
static long linux_setregs(pid_t pid, const struct linux_user_regs *l)
{
    struct reg r;

    if (syscall(SYS_ptrace, PT_GETREGS, pid, &r, 0) == -1) return -1;
    r.r_r15 = l->r15; r.r_r14 = l->r14; r.r_r13 = l->r13; r.r_r12 = l->r12;
    r.r_rbp = l->rbp; r.r_rbx = l->rbx; r.r_r11 = l->r11; r.r_r10 = l->r10;
    r.r_r9 = l->r9; r.r_r8 = l->r8; r.r_rax = l->rax; r.r_rcx = l->rcx;
    r.r_rdx = l->rdx; r.r_rsi = l->rsi; r.r_rdi = l->rdi; r.r_rip = l->rip;
    r.r_rflags = l->eflags; r.r_rsp = l->rsp;
    return syscall(SYS_ptrace, PT_SETREGS, pid, &r, 0);
}

/* glibc: long ptrace(enum __ptrace_request, pid_t, void *addr, void *data) */
EXPORT long eac_ptrace(int req, ...)
{
    va_list ap;
    pid_t pid;
    void *addr, *data;
    long ret, word = 0;
    int sig;

    va_start(ap, req);
    pid = va_arg(ap, pid_t);
    addr = va_arg(ap, void *);
    data = va_arg(ap, void *);
    va_end(ap);

    switch (req)
    {
    case 0:  ret = bsd_ptrace(PT_TRACE_ME, 0, NULL, 0); break;            /* TRACEME */
    case 1: case 2:                                                       /* PEEKTEXT/DATA */
    {
        struct ptrace_io_desc io = { (req == 1) ? PIOD_READ_I : PIOD_READ_D, addr, &word, sizeof(word) };
        ret = bsd_ptrace(PT_IO, pid, (void *)&io, 0);
        if (ret == 0 && io.piod_len != sizeof(word)) { errno = EIO; ret = -1; }
        if (ret == 0) { errno = 0; ret = word; }                          /* glibc: value, errno 0 */
        break;
    }
    case 4: case 5:                                                       /* POKETEXT/DATA */
    {
        struct ptrace_io_desc io = { (req == 4) ? PIOD_WRITE_I : PIOD_WRITE_D, addr, &data, sizeof(data) };
        ret = bsd_ptrace(PT_IO, pid, (void *)&io, 0);
        if (ret == 0 && io.piod_len != sizeof(data)) { errno = EIO; ret = -1; }
        break;
    }
    case 7: case 9: case 17:                                              /* CONT, SINGLESTEP, DETACH */
        if ((sig = bsd_signo((long)data)) < 0) { errno = EIO; ret = -1; break; }
        ret = bsd_ptrace(req == 7 ? PT_CONTINUE : req == 9 ? PT_STEP : PT_DETACH,
                         pid, (void *)1, sig);                            /* (caddr_t)1 = where it stopped */
        break;
    case 8:  ret = bsd_ptrace(PT_KILL, pid, NULL, 0); break;              /* KILL */
    case 16: ret = bsd_ptrace(PT_ATTACH, pid, NULL, 0); break;            /* ATTACH (stops it, as on Linux) */
    case 24:                                                              /* SYSCALL: run to next syscall entry/exit */
        if ((sig = bsd_signo((long)data)) < 0) { errno = EIO; ret = -1; break; }
        ret = bsd_ptrace(PT_SYSCALL, pid, (void *)1, sig);
        break;
    case 12: ret = linux_getregs(pid, (struct linux_user_regs *)data); break;        /* GETREGS */
    case 13: ret = linux_setregs(pid, (const struct linux_user_regs *)data); break;  /* SETREGS */
    case 0x4200: set_trace_opts(pid, (long)data); ret = 0; break;         /* SETOPTIONS (remembered) */
    case 0x4201: if (data) *(unsigned long *)data = 0; ret = 0; break;    /* GETEVENTMSG: no events */
    case 0x4202:                                                          /* GETSIGINFO */
    {
        struct ptrace_lwpinfo li;
        ret = bsd_ptrace(PT_LWPINFO, pid, (void *)&li, (int)sizeof(li));
        if (ret == 0 && data)
        {
            int *si = data;                       /* Linux siginfo: signo, errno, code, then a union */
            memset(data, 0, 128);
            si[0] = (li.pl_flags & PL_FLAG_SI) ? linux_signo(li.pl_siginfo.si_signo) : 5;   /* SIGTRAP */
            si[1] = (li.pl_flags & PL_FLAG_SI) ? li.pl_siginfo.si_errno : 0;
            si[2] = (li.pl_flags & PL_FLAG_SI) ? li.pl_siginfo.si_code : 0x80;              /* SI_KERNEL */
        }
        break;
    }
    default: errno = EIO; ret = -1; break; /* SEIZE, INTERRUPT, ...: no safe mapping yet */
    }
    sig = errno;                          /* fprintf may change errno; PEEK callers read it */
    fprintf(stderr, "eac-netfix: ptrace(req=%#x, pid=%d, addr=%p, data=%p) = %ld errno=%d\n",
            req, (int)pid, addr, data, ret, ret == -1 ? sig : 0);
    errno = sig;
    return ret;
}

/*
 * raise/kill/waitpid/wait4/wait@GLIBC_2.2.5 with all signal numbers
 * translated (PLAN 41).  EAC's anti-debug check forks a child that does
 * ptrace(PTRACE_TRACEME) + raise(SIGSTOP) while the parent waits for it to
 * stop.  libc6-shim asserted on raise(19) ("Assertion failed: (sig != -1),
 * function shim_raise_impl"), and its waitpid/wait4 pass FreeBSD's status
 * through, so a stopped child would report FreeBSD SIGSTOP 17 = Linux
 * SIGCHLD.  The FreeBSD syscalls are called directly: plain kill()/wait4()
 * here would bind to our own GLIBC_2.2.5 definitions.
 */
#include <sys/thr.h>
#include <sys/wait.h>
#include <sys/resource.h>

__asm__(".symver eac_raise,raise@@GLIBC_2.2.5");
__asm__(".symver eac_kill,kill@@GLIBC_2.2.5");
__asm__(".symver eac_waitpid,waitpid@@GLIBC_2.2.5");
__asm__(".symver eac_wait4,wait4@@GLIBC_2.2.5");
__asm__(".symver eac_wait,wait@@GLIBC_2.2.5");

EXPORT int eac_raise(int linux_sig)
{
    long tid;
    int sig = bsd_signo(linux_sig);

    if (sig < 0) { errno = EINVAL; return -1; }
    thr_self(&tid);
    return thr_kill(tid, sig);            /* raise() = signal to the calling thread */
}

EXPORT int eac_kill(pid_t pid, int linux_sig)
{
    int sig = bsd_signo(linux_sig);

    if (sig < 0) { errno = EINVAL; return -1; }
    /* Linux: SIGKILL kills a ptrace-stopped child at once.  FreeBSD leaves
     * it queued until the tracer resumes it (kern_sig.c tdsendsignal: "If
     * traced process is already stopped, then no further action is
     * necessary"), so the caller's waitpid() would hang.  PT_KILL kills it
     * now; it fails harmlessly (EBUSY/EPERM/ESRCH) when we are not its
     * tracer or it is not stopped, and plain kill() runs as before. */
    if (sig == SIGKILL && pid > 0 && syscall(SYS_ptrace, PT_KILL, pid, NULL, 0) == 0) return 0;
    return syscall(SYS_kill, pid, sig);
}

/* FreeBSD wait status -> Linux.  Same encoding (exit code << 8, stop:
 * sig << 8 | 0x7f, death: sig | 0x80 core) except the signal numbers and
 * "continued" (FreeBSD 0x13, Linux 0xffff). */
static int linux_wstatus(int st)
{
    if (WIFSTOPPED(st)) return (linux_signo(WSTOPSIG(st)) << 8) | 0x7f;
    if (WIFCONTINUED(st)) return 0xffff;
    if (WIFSIGNALED(st)) return linux_signo(WTERMSIG(st)) | (st & 0x80);
    return st;                            /* exited: identical */
}

/* Linux WNOHANG 1, WUNTRACED 2, WCONTINUED 8 (FreeBSD 4); __WALL/__WCLONE/
 * __WNOTHREAD (high bits) have no FreeBSD meaning: every child is waited. */
static int bsd_wopts(int lopts)
{
    return (lopts & 1 ? WNOHANG : 0) | (lopts & 2 ? WUNTRACED : 0) | (lopts & 8 ? WCONTINUED : 0);
}

EXPORT pid_t eac_wait4(pid_t pid, int *status, int lopts, struct rusage *ru)
{
    int st = 0;
    pid_t r = syscall(SYS_wait4, pid, &st, bsd_wopts(lopts), ru);   /* struct rusage: same layout on amd64 */

    if (r > 0)
    {
        int lst = linux_wstatus(st), saved = errno;
        long code = -1;

        /* A ptrace syscall stop is a SIGTRAP stop on both systems; Linux
         * sets bit 0x80 in the signal when the tracer asked for
         * PTRACE_O_TRACESYSGOOD. */
        if (WIFSTOPPED(st) && WSTOPSIG(st) == SIGTRAP && syscall_stop(r, &code)
            && (get_trace_opts(r) & LNX_PTRACE_O_TRACESYSGOOD))
            lst = ((SIGTRAP | 0x80) << 8) | 0x7f;
        if (WIFSTOPPED(st) || WIFSIGNALED(st))     /* traced children: show EAC's sequence */
            fprintf(stderr, "eac-netfix: wait4(%d) -> pid %d status %#x (FreeBSD %#x, syscall %ld)\n",
                    (int)pid, (int)r, lst, st, code);
        errno = saved;
        if (status) *status = lst;
    }
    return r;
}

/* Raw Linux ptrace (syscall 101) from EAC's own code, forwarded here by
 * ntdll's linux_syscall_emulate.  Returns the value or -errno, the raw
 * syscall convention (errno numbers used here are equal on both systems).
 * Raw PEEK* writes the word to *data, unlike the libc wrapper. */
EXPORT long eac_netfix_ptrace_raw(long req, long pid, long addr, long data)
{
    long r;

    if (req >= 1 && req <= 3)
    {
        errno = 0;
        r = eac_ptrace((int)req, (pid_t)pid, (void *)addr, NULL);
        if (r == -1 && errno) return -errno;
        if (data) *(long *)data = r;
        return 0;
    }
    r = eac_ptrace((int)req, (pid_t)pid, (void *)addr, (void *)data);
    return r == -1 ? -errno : r;
}

EXPORT pid_t eac_waitpid(pid_t pid, int *status, int lopts)
{
    return eac_wait4(pid, status, lopts, NULL);
}

EXPORT pid_t eac_wait(int *status)
{
    return eac_wait4(-1, status, 0, NULL);
}
