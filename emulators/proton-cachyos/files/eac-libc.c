/*
 * eac-libc.c: a stand-in "libc.so" for Easy Anti-Cheat's Wine module loader.
 *
 * Installed as <ntdll.so dir>/eac-glibc/libc.so.6 and loaded (RTLD_LOCAL)
 * by Wine's ntdll at startup when WINE_HACK_NATIVE_SYSCALLS=1 (see the
 * FreeBSD part of signal_x86_64.c).
 *
 * Why: the EAC bootstrapper (start_protected_game.exe) loads its Linux
 * anti-cheat module like this, from Windows code, using raw Linux syscalls:
 *   memfd_create + write the module -> read /proc/<pid>/maps -> find a
 *   mapped object whose path contains "libc.so" -> look up dlopen/dlsym
 *   (or __libc_dlopen_mode/__libc_dlsym) in that object's in-memory ELF
 *   symbol table -> call dlopen("/proc/self/fd/N") on the memfd.
 * On FreeBSD the first "libc.so" is /lib/libc.so.7, whose dlopen/dlsym
 * are weak stubs that only work when rtld resolves them, not when called
 * by address.  And "/proc/self/fd/N" does not exist for native processes.
 * Wine's fake /proc/self/maps hides /lib/libc.so.7, so EAC finds this file
 * instead; these functions translate Linux dlopen() conventions and hand
 * off to the real FreeBSD rtld.
 *
 * The module itself is a glibc-linked Linux .so; its libc.so.6 /
 * libpthread.so.0 dependencies are mapped to libc6-shim by the LD_LIBMAP
 * that c6-shim-env puts in the environment (freebsd-run.sh).
 *
 * This object exports strong dlopen/dlsym/dlerror/dlclose, so a plain
 * dlopen() call in here would bind to ourselves.  The real ones come from
 * dlfunc(RTLD_NEXT, ...): nothing loaded after us defines them, so FreeBSD
 * rtld falls back to its own exports.  dlfunc and fdlopen are not
 * overridden here and resolve to rtld as in any program.
 */
#include <dlfcn.h>
#include <link.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <string.h>
#include <unistd.h>

#define EXPORT __attribute__((visibility("default")))

static void *(*real_dlopen)(const char *, int);
static void *(*real_dlsym)(void *, const char *);
static char *(*real_dlerror)(void);
static int (*real_dlclose)(void *);

/*
 * glibc's ld.so rewrites the pointer entries of every object's in-memory
 * .dynamic table (DT_HASH, DT_GNU_HASH, DT_SYMTAB, DT_STRTAB, ...) to
 * absolute addresses, and EAC's loader uses them as pointers.  FreeBSD's
 * rtld leaves them as offsets from the load base (e.g. DT_GNU_HASH = 0x458),
 * so EAC read zeros near address 0 and divided by nbuckets = 0
 * (start_protected_game.exe+0x1D45D).  Do glibc's rewrite for this one
 * object.  rtld keeps its own parsed copy, so it is not affected.
 */
static int fix_dynamic_cb(struct dl_phdr_info *info, size_t size, void *self)
{
    const ElfW(Phdr) *ph;
    ElfW(Dyn) *dyn = NULL, *d;
    size_t page = getpagesize();
    uintptr_t lo, hi, relro_lo = 0, relro_hi = 0;
    int i, found = 0;

    (void)size;
    /* self == NULL: every object (eac_fix_dynamic_all) except rtld and the
     * vdso; else only the object holding `self` (this library). */
    if (!self)
    {
        /* only Wine's own objects (its unix libraries and the loader): EAC
         * looks into Wine; other libraries (NVIDIA's driver, ...) may read
         * their own .dynamic and are left exactly as rtld set them up */
        const char *n = info->dlpi_name;
        size_t len = n ? strlen(n) : 0;
        if (!n || n[0] != '/') return 0;
        if (!strstr(n, "/lib/wine/") && !(len > 5 && !strcmp(n + len - 5, "/wine"))) return 0;
        found = 1;
    }
    for (i = 0; i < info->dlpi_phnum; i++)
    {
        ph = &info->dlpi_phdr[i];
        if (self && ph->p_type == PT_LOAD && (uintptr_t)self >= info->dlpi_addr + ph->p_vaddr &&
            (uintptr_t)self < info->dlpi_addr + ph->p_vaddr + ph->p_memsz) found = 1;
        if (ph->p_type == PT_DYNAMIC) dyn = (ElfW(Dyn) *)(info->dlpi_addr + ph->p_vaddr);
        if (ph->p_type == PT_GNU_RELRO)
        {
            /* rtld made only the whole pages of this range read-only */
            relro_lo = (info->dlpi_addr + ph->p_vaddr) & ~(page - 1);
            relro_hi = (info->dlpi_addr + ph->p_vaddr + ph->p_memsz) & ~(page - 1);
        }
    }
    if (!found || !dyn) return 0;

    for (d = dyn; d->d_tag != DT_NULL; d++) ;
    lo = (uintptr_t)dyn & ~(page - 1);                  /* .dynamic is read-only (RELRO) */
    hi = ((uintptr_t)(d + 1) + page - 1) & ~(page - 1);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) return 1;
    for (d = dyn; d->d_tag != DT_NULL; d++)
    {
        switch (d->d_tag)
        {
        case DT_HASH: case DT_GNU_HASH: case DT_SYMTAB: case DT_STRTAB:
        case DT_VERSYM: case DT_VERDEF: case DT_VERNEED:   /* symbol lookup only */
            if (d->d_un.d_ptr < info->dlpi_addr) d->d_un.d_ptr += info->dlpi_addr;
            break;
        }
    }
    /* Put back read-only only if rtld had it read-only (whole RELRO pages).
     * Depending on the link, .dynamic can share a page with .got/.data/.bss,
     * which must stay writable (making it read-only crashed us at once). */
    if (lo >= relro_lo && hi <= relro_hi && relro_hi > relro_lo)
        mprotect((void *)lo, hi - lo, PROT_READ);
    return self ? 1 : 0;                                /* one object: stop; all: go on */
}

/* glibc's .dynamic rewrite for every loaded Wine object (PLAN 77).  EAC's Linux
 * module looks up symbols of other libraries itself, e.g. Wine's ntdll.so,
 * through their in-memory .dynamic (glibc: absolute addresses; FreeBSD:
 * offsets).  Called by ntdll when Wine starts and after it dlopens a unix
 * library; already-absolute entries are left alone, so it is idempotent. */
EXPORT void eac_fix_dynamic_all(void)
{
    dl_iterate_phdr(fix_dynamic_cb, NULL);
}

/* Look up rtld's real dl* functions once, when we are loaded. */
__attribute__((constructor)) static void find_real(void)
{
    dl_iterate_phdr(fix_dynamic_cb, (void *)find_real);
    real_dlopen  = (void *(*)(const char *, int))dlfunc(RTLD_NEXT, "dlopen");
    real_dlsym   = (void *(*)(void *, const char *))dlfunc(RTLD_NEXT, "dlsym");
    real_dlerror = (char *(*)(void))dlfunc(RTLD_NEXT, "dlerror");
    real_dlclose = (int (*)(void *))dlfunc(RTLD_NEXT, "dlclose");
}

/* Linux RTLD_* bits -> FreeBSD (LAZY 1, NOW 2, GLOBAL 0x100, NODELETE
 * 0x1000 are the same; Linux NOLOAD is 4, DEEPBIND 8). */
static int bsd_mode(int m)
{
    int r = m & (RTLD_LAZY | RTLD_NOW | RTLD_GLOBAL | RTLD_NODELETE);
    if (m & 4) r |= RTLD_NOLOAD;
    if (m & 8) r |= RTLD_DEEPBIND;
    if (!(r & (RTLD_LAZY | RTLD_NOW))) r |= RTLD_NOW;
    return r;
}

/* "/proc/self/fd/N" or "/proc/<our pid>/fd/N" -> N, else -1. */
static int proc_fd(const char *path)
{
    const char *p;
    char *end;
    long n;

    if (!path || strncmp(path, "/proc/", 6)) return -1;
    p = path + 6;
    if (!strncmp(p, "self/", 5)) p += 5;
    else
    {
        n = strtol(p, &end, 10);
        if (end == p || *end != '/' || n != getpid()) return -1;
        p = end + 1;
    }
    if (strncmp(p, "fd/", 3)) return -1;
    p += 3;
    n = strtol(p, &end, 10);
    return (end != p && !*end && n >= 0 && n < 0x7fffffff) ? (int)n : -1;
}

/* Linux uses NULL for RTLD_DEFAULT; FreeBSD uses (void *)-2.
 * RTLD_NEXT is (void *)-1 on both. */
static void *bsd_handle(void *h)
{
    return h ? h : RTLD_DEFAULT;
}

/*
 * Hooks into Wine's ntdll (set by ntdll right after loading us, see
 * eac_libc_load in signal_x86_64.c).  Code inside the Linux module makes
 * raw *Linux* syscalls from wherever FreeBSD mapped it, so ntdll must know
 * that code is Linux, not Windows:
 *   loading(1/0): while we load an object on this thread, every blocked
 *     syscall of this thread is Linux (rtld and libc are in winesud's
 *     allowed ranges, so only the module's own init code can trap);
 *   add_range(start, end): executable segments of a loaded object.
 */
struct eac_hooks
{
    void (*loading)(int on);
    void (*add_range)(uintptr_t start, uintptr_t end);
};
static struct eac_hooks hooks;

static void replay_module_ranges(void);
EXPORT void eac_set_hooks(const struct eac_hooks *h)
{
    hooks = *h;
    replay_module_ranges();
}

/* Report the executable segments of the object loaded at `base`. */
static int add_ranges_cb(struct dl_phdr_info *info, size_t size, void *base)
{
    int i;

    (void)size;
    if (info->dlpi_addr != (uintptr_t)base) return 0;
    for (i = 0; i < info->dlpi_phnum; i++)
    {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type == PT_LOAD && (ph->p_flags & PF_X))
            hooks.add_range(info->dlpi_addr + ph->p_vaddr,
                            info->dlpi_addr + ph->p_vaddr + ph->p_memsz);
    }
    return 1;
}


/*
 * Child mode (PLAN 53).  EAC's anti-debug child re-execs Wine to start the
 * game under EAC's trace; netfix preloads this file into it (PLAN 52).  At
 * the game's entry point, before any Wine code ran, EAC calls our dlopen
 * through ptrace to load its Linux module there.  The module's own raw
 * Linux syscalls then reached the FreeBSD kernel unchanged (winesud drops
 * its settings on exec) and the child died of SIGSYS: EAC 210 (#2).
 *
 * So when dlopen loads the module and Wine has not set our hooks (no
 * eac_set_hooks call: not the bootstrapper), this thread gets winesud with
 * every object already mapped allowed, and a SIGSYS handler that
 *  - for a trap from a file-backed FreeBSD object (e.g. libc6-shim, which
 *    the module pulls in): allows that object too and retries;
 *  - for a trap from the module (memfd-backed, no path): performs the
 *    Linux syscall (the common ones; /proc goes to linprocfs) and logs it
 *    as "eac-libc child: Linux syscall N ...".
 * When Wine's ntdll starts in this process it loads us again and calls
 * eac_set_hooks: the module's code ranges are passed on, and ntdll's full
 * emulator takes over (its own winesud setup replaces ours).
 * The winesud interface is copied from kmod/winesud/winesud.h (keep in sync).
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <time.h>
#include <ucontext.h>
#include <kenv.h>
#include <sys/ioctl.h>
#include <sys/ioccom.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/syscall.h>
#include <sys/thr.h>
#include <sys/types.h>
#include <sys/umtx.h>
#include <sys/uio.h>
#include <sys/user.h>
#include <limits.h>
#include <machine/psl.h>

#define WINESUD_MAX_RANGES 8
#define WINESUD_SI_CODE    2
struct winesud_range { uint64_t start, len; };
struct winesud_args
{
    uint64_t selector;
    uint32_t nranges, flags;
    struct winesud_range ranges[WINESUD_MAX_RANGES];
};
#define WINESUD_IOC_ON _IOW('W', 1, struct winesud_args)

static int child_on;                         /* winesud set up on the loading thread */
static int sud_fd = -1;
static struct winesud_args sud;              /* allowed ranges (all module threads) */
static volatile char sud_lock;               /* guards sud between threads */
static struct { uintptr_t start, end; } mod_ranges[16];  /* module code, for ntdll */
static int n_mod_ranges;
static char vmmap_buf[512 * 1024];           /* KERN_PROC_VMMAP, read in the handler */

/* write() a line to stderr: usable in the signal handler */
static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    char line[1200];
    va_list ap;
    int n, e = errno;

    va_start(ap, fmt);
    n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n > 0) write(2, line, (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1);
    errno = e;
}

static long lnx_errno(int e)
{
    if (e >= 1 && e <= 34) return e;
    switch (e)
    {
    case EAGAIN: return 11;  case EDEADLK: return 35;   case ENAMETOOLONG: return 36;
    case ENOLCK: return 37;  case ENOSYS: return 38;    case ENOTEMPTY: return 39;
    case ELOOP: return 40;   case EOVERFLOW: return 75; case EOPNOTSUPP: return 95;
    case ETIMEDOUT: return 110; case EINPROGRESS: return 115;
    /* network errors (PLAN 86: they all came out as EINVAL 22) */
    case EALREADY: return 114;      case ENOTSOCK: return 88;       case EDESTADDRREQ: return 89;
    case EMSGSIZE: return 90;       case EPROTOTYPE: return 91;     case ENOPROTOOPT: return 92;
    case EPROTONOSUPPORT: return 93; case EAFNOSUPPORT: return 97;  case EADDRINUSE: return 98;
    case EADDRNOTAVAIL: return 99;  case ENETDOWN: return 100;      case ENETUNREACH: return 101;
    case ENETRESET: return 102;     case ECONNABORTED: return 103;  case ECONNRESET: return 104;
    case ENOBUFS: return 105;       case EISCONN: return 106;       case ENOTCONN: return 107;
    case ESHUTDOWN: return 108;     case ECONNREFUSED: return 111;  case EHOSTDOWN: return 112;
    case EHOSTUNREACH: return 113;  case ECANCELED: return 125;
    default: return 22;
    }
}
#define LRET(expr) do { long r_ = (long)(expr); ret = (r_ == -1) ? -lnx_errno(errno) : r_; } while (0)

/*
 * After a libc6-shim call failed: errno in Linux numbers (PLAN 86).  The
 * shim's native_to_linux_errno() knows 4 values (EAGAIN, ENOSYS, ETIMEDOUT,
 * EINPROGRESS: src/util.c "TODO: anything else?"), so ECONNREFUSED,
 * ECONNRESET, EHOSTUNREACH, ENOTCONN, EPIPE-like network errors and
 * ENAMETOOLONG/ELOOP/ENOTEMPTY reached Linux code as FreeBSD numbers
 * (refused = 61 = Linux ENODATA).  Values 1-34 are the same on both;
 * above FreeBSD's ELAST (97) a value is already Linux (the shim's 110,
 * 115).  38 stays: it is the shim's own Linux ENOSYS far more often than
 * FreeBSD's ENOTSOCK.  Translation happens here, at the call, because
 * glibc's __errno_location is declared const: code may read errno
 * through a pointer fetched before the call.
 */
static void shim_errno_fix(void)
{
    int e = errno;
    if (e >= 35 && e <= 97 && e != 38) errno = (int)lnx_errno(e);
}

static int lnx_oflags(long f)                /* same table as ntdll's linux_oflags */
{
    int r = f & 3;
    if (f & 0x40) r |= O_CREAT;     if (f & 0x80) r |= O_EXCL;      if (f & 0x100) r |= O_NOCTTY;
    if (f & 0x200) r |= O_TRUNC;    if (f & 0x400) r |= O_APPEND;   if (f & 0x800) r |= O_NONBLOCK;
    if (f & 0x1000) r |= O_DSYNC;   if (f & 0x100000) r |= O_SYNC;  if (f & 0x4000) r |= O_DIRECT;
    if (f & 0x10000) r |= O_DIRECTORY; if (f & 0x20000) r |= O_NOFOLLOW; if (f & 0x80000) r |= O_CLOEXEC;
#ifdef O_PATH
    if (f & 0x200000) r |= O_PATH;              /* Linux O_PATH; O_NOATIME 0x40000 has no FreeBSD flag */
#endif
    return r;
}

static int lnx_mmap_flags(long f)            /* same table as ntdll's linux_mmap_flags */
{
    int r = f & 3;
    if (f & 0x10) r |= MAP_FIXED;   if (f & 0x20) r |= MAP_ANON;    if (f & 0x40) r |= MAP_32BIT;
    if (f & 0x100000) r |= MAP_FIXED | MAP_EXCL;
    if (f & ~(0x3 | 0x10 | 0x20 | 0x40 | 0x100000 | 0x100 | 0x800 | 0x1000 | 0x2000 | 0x4000 | 0x8000 | 0x10000)) return -1;
    return r;
}

static int lnx_clockid(long c)
{
    switch (c)
    {
    case 0: return CLOCK_REALTIME;  case 1: return CLOCK_MONOTONIC;
    case 2: return CLOCK_PROCESS_CPUTIME_ID; case 3: return CLOCK_THREAD_CPUTIME_ID;
    case 4: return CLOCK_MONOTONIC; case 5: return CLOCK_REALTIME_FAST;
    case 6: return CLOCK_MONOTONIC_FAST; case 7: return CLOCK_UPTIME;
    default: return -1;
    }
}

struct lnx_stat                              /* Linux x86-64 struct stat, 144 bytes */
{
    uint64_t st_dev, st_ino, st_nlink;
    uint32_t st_mode, st_uid, st_gid, pad0;
    uint64_t st_rdev;
    int64_t st_size, st_blksize, st_blocks;
    int64_t st_atime_sec, st_atime_nsec, st_mtime_sec, st_mtime_nsec, st_ctime_sec, st_ctime_nsec;
    int64_t reserved[3];
};

static long put_stat(int r, const struct stat *s, struct lnx_stat *l)
{
    if (r == -1) return -lnx_errno(errno);
    memset(l, 0, sizeof(*l));
    l->st_dev = s->st_dev; l->st_ino = s->st_ino; l->st_nlink = s->st_nlink;
    l->st_mode = s->st_mode; l->st_uid = s->st_uid; l->st_gid = s->st_gid;
    l->st_rdev = s->st_rdev; l->st_size = s->st_size; l->st_blksize = s->st_blksize; l->st_blocks = s->st_blocks;
    l->st_atime_sec = s->st_atim.tv_sec; l->st_atime_nsec = s->st_atim.tv_nsec;
    l->st_mtime_sec = s->st_mtim.tv_sec; l->st_mtime_nsec = s->st_mtim.tv_nsec;
    l->st_ctime_sec = s->st_ctim.tv_sec; l->st_ctime_nsec = s->st_ctim.tv_nsec;
    return 0;
}

/* /proc/... -> linprocfs (/compat/linux/proc/..., "self" as our pid):
 * Linux-format files for native processes.  Other paths unchanged. */
static const char *lnx_path(const char *p, char *buf, size_t size)
{
    if (p && !strcmp(p, "/etc/mtab")) return "/compat/linux/proc/mounts";   /* Linux: -> /proc/self/mounts */
    if (!p || strncmp(p, "/proc/", 6)) return p;
    if (!strncmp(p + 6, "self/", 5) || !strcmp(p + 6, "self"))
        snprintf(buf, size, "/compat/linux/proc/%d%s", (int)getpid(), p + 10);
    else
        snprintf(buf, size, "/compat/linux%s", p);
    return buf;
}

/*
 * readlink("/proc/self/fd/N") as Linux answers it (PLAN 84).  On FreeBSD
 * that path fails for a native process: lnx_path() makes it
 * /compat/linux/proc/<pid>/fd/N, linprocfs' fd is a link to "/dev/fd", and
 * a native process resolves that to the native fdescfs (no linrdlnk), where
 * readlink is EINVAL; libc6-shim's readlink refuses /proc/self/fd outright
 * (EACCES).  So the module could never learn which file an fd (e.g. one
 * passed to its mmap hook) belongs to.  The kernel knows: fcntl(F_KINFO)
 * gives the fd's path (as ntdll's linux_readlink_proc does).  Names as
 * Linux: files by path, memfds "/memfd:<name> (deleted)", sockets and
 * pipes "socket:[ino]" / "pipe:[ino]", others "anon_inode:[...]".
 * Returns 1 and the Linux result (length, or -errno) in *ret when `path`
 * is such a link, 0 otherwise.  Linux readlink does not NUL-terminate.
 */
/* memfd names: FreeBSD creates memfds as SHM_ANON objects without a path,
 * so F_KINFO cannot name them.  The stand-in's memfd_create (glibc symbol
 * and Linux syscall 319) notes fd -> name; the inode guards against a
 * reused fd number. */
static struct { int fd; ino_t ino; char name[64]; int is_path; } memfd_names[64];
static int memfd_lock;
static void memfd_note(int fd, const char *name)
{
    struct stat st;
    int i, slot = -1;

    if (fd < 0 || fstat(fd, &st)) return;
    while (__atomic_test_and_set(&memfd_lock, __ATOMIC_ACQUIRE)) ;
    for (i = 0; i < 64 && slot < 0; i++) if (memfd_names[i].fd == fd || !memfd_names[i].name[0]) slot = i;
    if (slot < 0) slot = fd % 64;
    memfd_names[slot].fd = fd;
    memfd_names[slot].ino = st.st_ino;
    snprintf(memfd_names[slot].name, sizeof(memfd_names[slot].name), "%s", name ? name : "");
    if (!memfd_names[slot].name[0]) memfd_names[slot].name[0] = ' ', memfd_names[slot].name[1] = 0;
    memfd_names[slot].is_path = 0;
    __atomic_clear(&memfd_lock, __ATOMIC_RELEASE);
}
/* a faked Linux file (e.g. /proc/<pid>/maps) served from a memfd: readlink
 * of its fd gives that path, as on Linux */
static void memfd_note_path(int fd, const char *path)
{
    int i;
    memfd_note(fd, path);
    while (__atomic_test_and_set(&memfd_lock, __ATOMIC_ACQUIRE)) ;
    for (i = 0; i < 64; i++) if (memfd_names[i].fd == fd) memfd_names[i].is_path = 1;
    __atomic_clear(&memfd_lock, __ATOMIC_RELEASE);
}
static int memfd_name_of(int fd, char *out, size_t size)   /* 1 name, 2 path */
{
    struct stat st;
    int i, found = 0;

    if (fstat(fd, &st)) return 0;
    while (__atomic_test_and_set(&memfd_lock, __ATOMIC_ACQUIRE)) ;
    for (i = 0; i < 64 && !found; i++)
        if (memfd_names[i].name[0] && memfd_names[i].fd == fd && memfd_names[i].ino == st.st_ino)
        {
            snprintf(out, size, "%s", memfd_names[i].name[0] == ' ' ? "" : memfd_names[i].name);
            found = memfd_names[i].is_path ? 2 : 1;
        }
    __atomic_clear(&memfd_lock, __ATOMIC_RELEASE);
    return found;
}

/*
 * memfd names across exec (PLAN 88).  FreeBSD keeps no memfd name in the
 * kernel (without Hearth's kernel patch), and our notes live in process
 * memory, which exec wipes; but fds without close-on-exec survive.  EAC's
 * bootstrapper creates the in-game module's memfd in a forked child that
 * then execs the game, so the name was lost exactly there.  netfix's
 * execve wrapper asks eac_memfd_env() for "fd:ino:name;..." and passes it
 * as EAC_STANDIN_MEMFDS; the constructor below takes the entries back when
 * the fd still holds the same object (inode).
 */
EXPORT int eac_memfd_env(char *out, size_t size)
{
    size_t used = 0;
    struct stat st;
    int i, n;

    if (size) out[0] = 0;
    while (__atomic_test_and_set(&memfd_lock, __ATOMIC_ACQUIRE)) ;
    for (i = 0; i < 64; i++)
    {
        int fl;
        if (!memfd_names[i].name[0] || memfd_names[i].is_path || strchr(memfd_names[i].name, ';')) continue;
        if (fstat(memfd_names[i].fd, &st) || st.st_ino != memfd_names[i].ino) continue;   /* closed / reused */
        if ((fl = fcntl(memfd_names[i].fd, F_GETFD)) == -1 || (fl & FD_CLOEXEC)) continue; /* not inherited */
        n = snprintf(out + used, size - used, "%d:%lu:%s;", memfd_names[i].fd, (unsigned long)memfd_names[i].ino,
                     memfd_names[i].name[0] == ' ' ? "" : memfd_names[i].name);
        if (n < 0 || (size_t)n >= size - used) break;
        used += n;
    }
    __atomic_clear(&memfd_lock, __ATOMIC_RELEASE);
    return (int)used;
}
__attribute__((constructor)) static void memfd_env_restore(void)
{
    const char *e = getenv("EAC_STANDIN_MEMFDS");
    char name[64];
    struct stat st;

    while (e && *e)
    {
        int fd = -1, k = 0;
        unsigned long ino = 0;
        if (sscanf(e, "%d:%lu:%n", &fd, &ino, &k) < 2 || !k) break;
        e += k;
        {
            size_t l = strcspn(e, ";");
            snprintf(name, sizeof(name), "%.*s", (int)(l < sizeof(name) ? l : sizeof(name) - 1), e);
            e += l;
            if (*e == ';') e++;
        }
        if (fd >= 0 && fstat(fd, &st) == 0 && (unsigned long)st.st_ino == ino) memfd_note(fd, name);
    }
}

/* Shared-memory ranges ntdll mapped from wineserver's anonymous mappings
 * (memfd_create("wine-mapping") in server/mapping.c): FreeBSD drops memfd
 * names, so /proc/self/maps could not show Linux's "/memfd:wine-mapping
 * (deleted)" for them.  Ring of 256; an entry counts only while the range
 * is still a POSIX shm mapping (the maps generator checks the flag). */
static struct { uintptr_t start, end; char name[32]; uint64_t dev, ino; } shm_ranges[256];
static unsigned shm_next;
static int shm_lock;
EXPORT void eac_note_shm(int fd, const char *name, void *addr, size_t len)
{
    char cur[64] = "";
    struct stat st;
    unsigned i;
    uintptr_t a = (uintptr_t)addr;

    if (fd >= 0 && !memfd_name_of(fd, cur, sizeof(cur))) memfd_note(fd, name);
    if (!addr || !len) return;
    while (__atomic_test_and_set(&shm_lock, __ATOMIC_ACQUIRE)) ;
    for (i = 0; i < 256; i++)                     /* drop overlapping (remapped) ranges */
        if (shm_ranges[i].end > a && shm_ranges[i].start < a + len) shm_ranges[i].end = 0;
    i = shm_next++ % 256;
    shm_ranges[i].start = a;
    shm_ranges[i].end = a + len;
    snprintf(shm_ranges[i].name, sizeof(shm_ranges[i].name), "%s", name);
    shm_ranges[i].dev = shm_ranges[i].ino = 0;
    if (fd >= 0 && fstat(fd, &st) == 0) { shm_ranges[i].dev = st.st_dev; shm_ranges[i].ino = st.st_ino; }
    __atomic_clear(&shm_lock, __ATOMIC_RELEASE);
}
static int shm_name_at(uintptr_t a, char *out, size_t size, uint64_t *dev, unsigned long *ino)
{
    unsigned i;
    int found = 0;
    while (__atomic_test_and_set(&shm_lock, __ATOMIC_ACQUIRE)) ;
    for (i = 0; i < 256 && !found; i++)
        if (shm_ranges[i].end && a >= shm_ranges[i].start && a < shm_ranges[i].end)
        {
            snprintf(out, size, "/memfd:%s (deleted)", shm_ranges[i].name);
            *dev = shm_ranges[i].dev;
            *ino = (unsigned long)shm_ranges[i].ino;
            found = 1;
        }
    __atomic_clear(&shm_lock, __ATOMIC_RELEASE);
    return found;
}

/*
 * A FreeBSD path as a Linux program sees it (PLAN 138).  Files that Linux
 * programs (Steam, its overlay) create under the Linuxulator's emulation
 * root, /compat/linux by default, appear to them without that prefix:
 * Steam's /dev/shm/u1001-Shm_* objects are /compat/linux/dev/shm/... here,
 * and EAC's module read that prefix back through readlink(/proc/self/fd/N).
 * Linux has no such directory.  The root is compat.linux.emul_path, read
 * once.  Returns `p` past the prefix, or `p` unchanged.
 */
static const char *lnx_view_path(const char *p)
{
    static char root[256];
    static size_t rlen = (size_t)-1;
    size_t len = sizeof(root);

    if (rlen == (size_t)-1)
    {
        if (sysctlbyname("compat.linux.emul_path", root, &len, NULL, 0) != 0 || !root[0])
            strcpy(root, "/compat/linux");
        rlen = strlen(root);
        while (rlen > 1 && root[rlen - 1] == '/') root[--rlen] = 0;  /* no trailing slash */
    }
    if (p && rlen > 1 && !strncmp(p, root, rlen) && p[rlen] == '/') return p + rlen;
    return p;
}

static int fd_link_logged;
static int proc_fd_link(const char *path, char *out, size_t size, long *ret)
{
    struct kinfo_file kf;
    struct stat st;
    char tmp[PATH_MAX + 32];
    int fd = proc_fd(path), n;

    if (fd < 0) return 0;
    memset(&kf, 0, sizeof(kf));
    kf.kf_structsize = sizeof(kf);
    if (fcntl(fd, F_KINFO, &kf) == -1) { *ret = -2; return 1; }   /* no such fd: ENOENT */
    if (kf.kf_type == KF_TYPE_SOCKET || kf.kf_type == KF_TYPE_PIPE)   /* kf_path is "internet" etc. */
    {
        /* FreeBSD sockets have no inode number: use the protocol control
         * block's address folded to 32 bits (stable per socket, non-zero) */
        unsigned long ino = fstat(fd, &st) == 0 ? (unsigned long)st.st_ino : 0;
        if (!ino && kf.kf_type == KF_TYPE_SOCKET)
            ino = (unsigned long)((kf.kf_un.kf_sock.kf_sock_pcb >> 4) ^ (kf.kf_un.kf_sock.kf_sock_pcb >> 36)) & 0xffffffffu;
        n = snprintf(tmp, sizeof(tmp), "%s:[%lu]", kf.kf_type == KF_TYPE_SOCKET ? "socket" : "pipe", ino ? ino : 1ul);
    }
    else if (kf.kf_type == KF_TYPE_SHM && !strncmp(kf.kf_path, "memfd:", 6))   /* kernel with Hearth's
                                                                       * memfd-name patch (PLAN 88) */
        n = snprintf(tmp, sizeof(tmp), "/%s (deleted)", kf.kf_path);
    else if (kf.kf_type == KF_TYPE_SHM && kf.kf_path[0])              /* POSIX shm_open: Linux /dev/shm */
        n = snprintf(tmp, sizeof(tmp), "/dev/shm%s%s", kf.kf_path[0] == '/' ? "" : "/", kf.kf_path);
    else if (kf.kf_type == KF_TYPE_SHM)                                /* memfd (SHM_ANON) */
    {
        char name[64] = "";
        if (memfd_name_of(fd, name, sizeof(name)) == 2) n = snprintf(tmp, sizeof(tmp), "%s", name);
        else n = snprintf(tmp, sizeof(tmp), "/memfd:%s (deleted)", name);
    }
    else if ((kf.kf_type == KF_TYPE_VNODE || kf.kf_type == KF_TYPE_DEV || kf.kf_type == KF_TYPE_PTS ||
              kf.kf_type == KF_TYPE_FIFO) && kf.kf_path[0])
        n = snprintf(tmp, sizeof(tmp), "%s", lnx_view_path(kf.kf_path));   /* PLAN 138 */
    /* Linux's names for its anonymous-inode fds (PLAN 87); libc6-shim's epoll
     * is a kqueue */
    else if (kf.kf_type == KF_TYPE_KQUEUE)   n = snprintf(tmp, sizeof(tmp), "anon_inode:[eventpoll]");
    else if (kf.kf_type == KF_TYPE_EVENTFD)  n = snprintf(tmp, sizeof(tmp), "anon_inode:[eventfd]");
    else if (kf.kf_type == KF_TYPE_TIMERFD)  n = snprintf(tmp, sizeof(tmp), "anon_inode:[timerfd]");
    else if (kf.kf_type == KF_TYPE_INOTIFY)  n = snprintf(tmp, sizeof(tmp), "anon_inode:inotify");
    else if (kf.kf_type == KF_TYPE_PROCDESC) n = snprintf(tmp, sizeof(tmp), "anon_inode:[pidfd]");
    else if (kf.kf_type == KF_TYPE_VNODE)    /* a file that is gone (unlinked): no path left */
        n = snprintf(tmp, sizeof(tmp), "/ (deleted)");
    else
        n = snprintf(tmp, sizeof(tmp), "anon_inode:[fd%d,type%d]", fd, kf.kf_type);
    if (n < 0) { *ret = -22; return 1; }
    /* which files the module asks about: each distinct target once, up to
     * 256 (a fixed count of 64 was used up by Wine's own DLLs before the
     * game's, e.g. eossdk, were mapped: PLAN 85) */
    if (fd_link_logged < 256)
    {
        static unsigned long seen[256];
        unsigned long hsh = 5381;
        const char *c;
        int i, dup = 0;
        for (c = tmp; *c; c++) hsh = hsh * 33 + (unsigned char)*c;
        for (i = 0; i < fd_link_logged; i++) if (seen[i] == hsh) dup = 1;
        if (!dup)
        {
            seen[fd_link_logged++] = hsh;
            say("eac-libc: readlink %s -> %s\n", path, tmp);
        }
    }
    if ((size_t)n > size) n = (int)size;
    memcpy(out, tmp, n);
    *ret = n;
    return 1;
}
/* the same for ntdll's Linux syscall emulator (readlink/readlinkat of
 * the module's raw syscalls once Wine runs) */
EXPORT int eac_fd_link(const char *path, char *out, size_t size, long *ret)
{
    return proc_fd_link(path, out, size, ret);
}

/* Linux /sys/class/dmi/id/<file> (and its real path /sys/devices/virtual/
 * dmi/id/) -> FreeBSD kenv name (SMBIOS, same data), as ntdll's dmi_files. */
static const struct { const char *file, *kenv; int root_only; } dmi_files[] =
{
    { "sys_vendor",      "smbios.system.maker",    0 },
    { "product_name",    "smbios.system.product",  0 },
    { "product_version", "smbios.system.version",  0 },
    { "product_family",  "smbios.system.family",   0 },
    { "product_sku",     "smbios.system.sku",      0 },
    { "product_serial",  "smbios.system.serial",   1 },   /* 0400 root on Linux */
    { "product_uuid",    "smbios.system.uuid",     1 },
    { "board_vendor",    "smbios.planar.maker",    0 },
    { "board_name",      "smbios.planar.product",  0 },
    { "board_version",   "smbios.planar.version",  0 },
    { "board_serial",    "smbios.planar.serial",   1 },
    { "bios_vendor",     "smbios.bios.vendor",     0 },
    { "bios_version",    "smbios.bios.version",    0 },
    { "bios_date",       "smbios.bios.reldate",    0 },
    { "chassis_vendor",  "smbios.chassis.maker",   0 },
    { "chassis_version", "smbios.chassis.version", 0 },
    { "chassis_serial",  "smbios.chassis.serial",  1 },
};

/* A DMI file's text (value + newline); -1 not a DMI path (or no such
 * kenv), -13 (EACCES) for root-only files read by a normal user. */
static int dmi_text(const char *p, char *buf, size_t size)
{
    const char *f;
    unsigned int i;
    int n;

    if (!strncmp(p, "/sys/class/dmi/id/", 18)) f = p + 18;
    else if (!strncmp(p, "/sys/devices/virtual/dmi/id/", 28)) f = p + 28;
    else return -1;
    for (i = 0; i < sizeof(dmi_files) / sizeof(dmi_files[0]); i++)
    {
        if (strcmp(f, dmi_files[i].file)) continue;
        if (dmi_files[i].root_only && geteuid() != 0) return -13;
        if (kenv(KENV_GET, dmi_files[i].kenv, buf, (int)size - 1) <= 0) return -1;
        n = (int)strlen(buf);
        buf[n++] = '\n';                                  /* sysfs values end in newline */
        return n;
    }
    return -1;
}

/* /proc/modules in Linux's format, from the kernel's real module list
 * (kldnext/kldstat).  linprocfs leaves the file empty; on Linux it is never
 * empty, and EAC's module reads it in the game (PLAN 71).  One line per
 * loaded kernel file, as Linux prints a module:
 *   "<name> <size> <refcount> - Live 0x0000000000000000"
 * (name without ".ko", the kernel itself left out as on Linux; addresses
 * are 0 for non-root on Linux too).  The real FreeBSD modules are listed:
 * nothing is hidden or invented. */
#include <sys/linker.h>
static int modules_text(char *buf, size_t size)
{
    struct kld_file_stat st;
    size_t len = 0;
    int id;

    for (id = kldnext(0); id > 0 && len + 128 < size; id = kldnext(id))
    {
        char name[MAXPATHLEN], *dot;
        int n;

        st.version = sizeof(st);
        if (kldstat(id, &st) != 0) continue;
        snprintf(name, sizeof(name), "%s", st.name);
        if ((dot = strstr(name, ".ko")) && !dot[3]) *dot = 0;
        if (!strcmp(name, "kernel")) continue;
        n = snprintf(buf + len, size - len, "%s %zu %d - Live 0x0000000000000000\n",
                     name, st.size, st.refs > 0 ? st.refs - 1 : 0);
        if (n > 0) len += (size_t)n < size - len ? (size_t)n : size - len - 1;
    }
    return (int)len;
}

/* FreeBSD signal set -> Linux /proc status mask (bit n-1 = Linux signal n).
 * FreeBSD and Linux share 1-6, 8, 9, 11, 13-15, 21, 22, 24-28; the rest
 * move (SIGBUS 10->7, SIGUSR1 30->10, ...).  SIGEMT, SIGINFO, SIGTHR have
 * no Linux twin.  Realtime: FreeBSD SIGRTMIN 65 -> Linux 34 (glibc keeps
 * 32/33).  Hearth PLAN 130. */
static unsigned long long linux_sigmask(const sigset_t *set)
{
    static const signed char map[32] = {
        0, 1, 2, 3, 4, 5, 6, 0, 8, 9, 7, 11, 31, 13, 14, 15,
        23, 19, 20, 18, 17, 21, 22, 29, 24, 25, 26, 27, 28, 0, 10, 12 };
    unsigned long long m = 0;
    int sig;
    for (sig = 1; sig < 32; sig++)
        if (map[sig] && sigismember(set, sig) == 1) m |= 1ULL << (map[sig] - 1);
    for (sig = 65; sig <= 95; sig++)                 /* realtime 65.. -> 34.. */
        if (sigismember(set, sig) == 1) m |= 1ULL << (sig - 65 + 34 - 1);
    return m;
}

/* /proc/<pid or self>/{status,comm,cmdline}: linprocfs has no comm, and
 * its status lacks the Linux fields EAC reads (TracerPid of the real
 * tracer).  Builds the Linux text from the kernel's kinfo_proc, like
 * ntdll's linux_virtual_file does in the bootstrapper.  Returns the length,
 * -1 if the path is not one of these, -2 (ENOENT) if the process is gone. */
static int proc_fake_text(const char *p, char *buf, size_t size)
{
    /* PLAN 109: Linux's comm / status Name: is the main thread's name, set to
     * the exe name by Wine (prctl there, pthread_set_name_np in env.c here);
     * p_comm stays "wine".  kinfo_proc carries the first (main) thread's. */
#define LINUX_COMM(kp) ((kp).ki_tdname[0] ? (kp).ki_tdname : (kp).ki_comm)
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, 0 };
    struct kinfo_proc kp;
    size_t len = sizeof(kp);
    const char *sub;
    char *end;
    long pid;
    int n;

    if (p && !strncmp(p, "/sys/", 5)) return dmi_text(p, buf, size);
    if (p && !strcmp(p, "/proc/modules")) return modules_text(buf, size);
    /* Linux files FreeBSD lacks or answers differently (PLAN 71 audit):
     * /etc/hostname holds the host name on Linux (FreeBSD: rc.conf); a
     * container probe under an unreadable /run gives EACCES here, ENOENT on
     * a Linux host outside a container. */
    if (p && !strcmp(p, "/etc/mtab"))                      /* Linux: -> /proc/self/mounts */
    {
        int fd = open("/compat/linux/proc/mounts", O_RDONLY | O_CLOEXEC);
        ssize_t got, n = 0;
        if (fd == -1) return -2;
        while (n < (ssize_t)size - 1 && (got = read(fd, buf + n, size - 1 - n)) > 0) n += got;
        close(fd);
        return (int)n;
    }
    if (p && !strcmp(p, "/etc/hostname"))
    {
        size_t n;
        if (gethostname(buf, size - 2)) return -2;
        buf[size - 2] = 0;
        n = strlen(buf);
        buf[n++] = '\n';
        return (int)n;
    }
    if (p && (!strncmp(p, "/run/host/", 10) || !strcmp(p, "/run/.containerenv")) &&
        access(p, F_OK) == -1 && errno == EACCES)
        return -2;
    if (!p || strncmp(p, "/proc/", 6)) return -1;
    if (!strncmp(p + 6, "self/", 5)) { pid = getpid(); sub = p + 11; }
    else
    {
        pid = strtol(p + 6, &end, 10);
        if (end == p + 6 || *end != '/' || pid <= 0) return -1;
        sub = end + 1;
    }
    if (strcmp(sub, "status") && strcmp(sub, "comm") && strcmp(sub, "cmdline")) return -1;
    if (!strcmp(sub, "cmdline"))
    {
        int amib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ARGS, (int)pid };
        len = size;
        if (sysctl(amib, 4, buf, &len, NULL, 0) != 0) return errno == ESRCH ? -2 : 0;
        return (int)len;
    }
    mib[3] = (int)pid;
    if (sysctl(mib, 4, &kp, &len, NULL, 0) != 0 || len < sizeof(kp)) return -2;
    if (!strcmp(sub, "comm")) return snprintf(buf, size, "%.15s\n", LINUX_COMM(kp));
    {
        /* 2026-12-28 (Hearth PLAN 130): the full Linux 6.x layout.  The old
         * text had 14 of Linux's ~55 fields; EAC's in-game watchdog reads
         * this file every ~2.5 s.  Seccomp: Valve's Wine installs one seccomp
         * filter in every Proton process on Linux ("Seccomp: 2",
         * "Seccomp_filters: 1"); our Wine uses winesud for the same job, so
         * report what a Linux Proton process shows.  Sizes come from
         * kinfo_proc (bytes / pages), signal masks are mapped to Linux
         * numbers (linux_sigmask), CPU masks from the online CPU count. */
        long pg = getpagesize() / 1024;                       /* kB per page */
        unsigned long vm_kb = (unsigned long)(kp.ki_size / 1024);
        unsigned long rss_kb = (unsigned long)kp.ki_rssize * pg;
        int ncpu = (int)sysconf(_SC_NPROCESSORS_ONLN);
        char cpus[64], cpulist[32];
        unsigned long long cpumask = ncpu >= 64 ? ~0ULL : (1ULL << ncpu) - 1;
        if (ncpu < 1) ncpu = 1;
        snprintf(cpus, sizeof(cpus), "%llx", cpumask);
        snprintf(cpulist, sizeof(cpulist), ncpu > 1 ? "0-%d" : "0", ncpu - 1);
        n = snprintf(buf, size,
                 "Name:\t%.15s\nUmask:\t0022\nState:\t%s\nTgid:\t%d\nNgid:\t0\nPid:\t%d\nPPid:\t%d\n"
                 "TracerPid:\t%d\nUid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\nFDSize:\t256\nGroups:\t%u \n"
                 "NStgid:\t%d\nNSpid:\t%d\nNSpgid:\t%d\nNSsid:\t%d\nKthread:\t0\n"
                 "VmPeak:\t%8lu kB\nVmSize:\t%8lu kB\nVmLck:\t%8u kB\nVmPin:\t%8u kB\n"
                 "VmHWM:\t%8lu kB\nVmRSS:\t%8lu kB\nRssAnon:\t%8lu kB\nRssFile:\t%8u kB\nRssShmem:\t%8u kB\n"
                 "VmData:\t%8lu kB\nVmStk:\t%8lu kB\nVmExe:\t%8lu kB\nVmLib:\t%8u kB\nVmPTE:\t%8lu kB\n"
                 "VmSwap:\t%8u kB\nHugetlbPages:\t%8u kB\nCoreDumping:\t0\nTHP_enabled:\t1\n"
                 "untag_mask:\t0xffffffffffffffff\nThreads:\t%d\nSigQ:\t0/127371\n"
                 "SigPnd:\t%016llx\nShdPnd:\t%016llx\nSigBlk:\t%016llx\nSigIgn:\t%016llx\nSigCgt:\t%016llx\n"
                 "CapInh:\t0000000000000000\nCapPrm:\t0000000000000000\nCapEff:\t0000000000000000\n"
                 "CapBnd:\t000001ffffffffff\nCapAmb:\t0000000000000000\nNoNewPrivs:\t0\n"
                 "Seccomp:\t2\nSeccomp_filters:\t1\n"
                 "Speculation_Store_Bypass:\tthread vulnerable\nSpeculationIndirectBranch:\tconditional enabled\n"
                 "Cpus_allowed:\t%s\nCpus_allowed_list:\t%s\nMems_allowed:\t1\nMems_allowed_list:\t0\n"
                 "voluntary_ctxt_switches:\t%ld\nnonvoluntary_ctxt_switches:\t%ld\n",
                 LINUX_COMM(kp), kp.ki_stat == SSTOP ? "t (tracing stop)" : pid == getpid() ? "R (running)" : "S (sleeping)",
                 kp.ki_pid, kp.ki_pid, kp.ki_ppid, kp.ki_tracer,
                 kp.ki_ruid, kp.ki_uid, kp.ki_svuid, kp.ki_uid,
                 kp.ki_rgid, kp.ki_groups[0], kp.ki_svgid, kp.ki_groups[0], kp.ki_groups[0],
                 kp.ki_pid, kp.ki_pid, kp.ki_pgid, kp.ki_sid,
                 vm_kb, vm_kb, 0u, 0u,
                 rss_kb, rss_kb, rss_kb, 0u, 0u,
                 (unsigned long)kp.ki_dsize * pg, (unsigned long)kp.ki_ssize * pg,
                 (unsigned long)kp.ki_tsize * pg, 0u, vm_kb / 512,
                 0u, 0u, kp.ki_numthreads,
                 linux_sigmask(&kp.ki_siglist), 0ULL, linux_sigmask(&kp.ki_sigmask),
                 linux_sigmask(&kp.ki_sigignore), linux_sigmask(&kp.ki_sigcatch),
                 cpus, cpulist,
                 kp.ki_rusage.ru_nvcsw, kp.ki_rusage.ru_nivcsw);
    }
    return n < 0 ? 0 : ((size_t)n >= size ? (int)size - 1 : n);
}

/* open() of a faked /proc file: a memfd holding the text.  1 and *ret set
 * (fd or -errno) when handled, 0 to open the real file. */
static int maps_path(const char *p, pid_t *pid);
static long proc_maps_fd(pid_t pid, long lflags);

static int proc_fake_open(const char *p, long lflags, long *ret)
{
    char text[4096];
    pid_t mpid;
    int n, fd;

    if (maps_path(p, &mpid)) { *ret = proc_maps_fd(mpid, lflags); return 1; }   /* PLAN 85 */
    n = proc_fake_text(p, text, sizeof(text));
    if (n == -1) return 0;
    if (n < 0) { *ret = n; return 1; }
    fd = memfd_create("linux-proc-file", (lflags & 0x80000) ? MFD_CLOEXEC : 0);
    if (fd != -1 && (write(fd, text, n) != n || lseek(fd, 0, SEEK_SET) == -1)) { close(fd); fd = -1; }
    *ret = fd == -1 ? -lnx_errno(errno) : fd;
    return 1;
}

/* stat() of a faked /proc file: a 0444 regular file of size 0, as Linux
 * shows proc files.  1 and *ret set when handled. */
static int proc_fake_stat(const char *p, struct lnx_stat *out, long *ret)
{
    char text[4096];
    struct stat st;
    int n = proc_fake_text(p, text, sizeof(text));

    if (n == -1) return 0;
    if (n < 0 && n != -13) { *ret = n; return 1; }
    memset(&st, 0, sizeof(st));
    st.st_mode = S_IFREG | (n == -13 ? 0400 : 0444);
    st.st_nlink = 1;
    st.st_uid = getuid();
    st.st_gid = getgid();
    *ret = put_stat(0, &st, out);
    return 1;
}

/* netfix (next to us) translates Linux ptrace/wait4/kill for the module,
 * as it does in the bootstrapper (PLAN 41-46); loaded on first use. */
static long (*nf_ptrace_raw)(long, long, long, long);
static long (*nf_wait4_raw)(long, long, long, long);
static int (*nf_kill)(int, int);
static void load_netfix(void)
{
    static int tried;
    Dl_info info;
    char path[1024], *slash;
    void *h;

    if (tried) return;
    tried = 1;
    if (!dladdr((void *)load_netfix, &info) || !info.dli_fname) return;
    snprintf(path, sizeof(path), "%s", info.dli_fname);
    if (!(slash = strrchr(path, '/'))) return;
    snprintf(slash, path + sizeof(path) - slash, "/libeac-netfix.so");
    if (!(h = real_dlopen(path, RTLD_NOW | RTLD_LOCAL))) return;
    nf_ptrace_raw = (long (*)(long, long, long, long))dlfunc(h, "eac_netfix_ptrace_raw");
    nf_wait4_raw = (long (*)(long, long, long, long))dlfunc(h, "eac_netfix_wait4_raw");
    nf_kill = (int (*)(int, int))dlvsym(h, "kill", "GLIBC_2.2.5");
}

/* One Linux syscall from the module (child mode).  Returns the Linux
 * result (value or -errno). */
static int memfd_create_impl(const char *name, unsigned int flags);

/* set when the last child_linux_syscall() hit its default case (glibc
 * syscall() then asks libc6-shim instead) */
static __thread int lnx_not_emulated;
/* set by glibc syscall(): no per-call log line (it logs each number once) */
static __thread int lnx_quiet;

/* Linux struct new_utsname (6 x char[65]): one answer for the module's raw
 * uname syscall (63) and its glibc uname() (PLAN 137), as ntdll answers */
static void lnx_uname(char *u)
{
    memset(u, 0, 6 * 65);
    strcpy(u, "Linux");
    if (gethostname(u + 65, 64)) strcpy(u + 65, "localhost");
    strcpy(u + 130, "6.12.0");
    strcpy(u + 195, "#1 SMP PREEMPT_DYNAMIC");
    strcpy(u + 260, "x86_64");
    strcpy(u + 325, "(none)");
}

static long child_linux_syscall(long nr, long a0, long a1, long a2, long a3, long a4, long a5)
{
    char pb[1024];
    struct stat st;
    long ret;
    int fl;

    switch (nr)
    {
    case 0:   LRET(read((int)a0, (void *)a1, a2)); break;
    case 1:   LRET(write((int)a0, (const void *)a1, a2)); break;
    case 2:   if (proc_fake_open((const char *)a0, a1, &ret)) break;
              LRET(open(lnx_path((const char *)a0, pb, sizeof(pb)), lnx_oflags(a1), (int)a2)); break;
    case 3:   LRET(close((int)a0)); break;
    case 4:   if (proc_fake_stat((const char *)a0, (struct lnx_stat *)a1, &ret)) break;
              ret = put_stat(stat(lnx_path((const char *)a0, pb, sizeof(pb)), &st), &st, (struct lnx_stat *)a1); break;
    case 5:   ret = put_stat(fstat((int)a0, &st), &st, (struct lnx_stat *)a1); break;
    case 6:   if (proc_fake_stat((const char *)a0, (struct lnx_stat *)a1, &ret)) break;
              ret = put_stat(lstat(lnx_path((const char *)a0, pb, sizeof(pb)), &st), &st, (struct lnx_stat *)a1); break;
    case 8:   LRET(lseek((int)a0, a1, (int)a2)); break;
    case 9:
        if ((fl = lnx_mmap_flags(a3)) == -1) { ret = -22; break; }
        {
            void *m = mmap((void *)a0, a1, (int)a2, fl, (fl & MAP_ANON) ? -1 : (int)a4, a5);
            ret = (m == MAP_FAILED) ? -lnx_errno(errno) : (long)m;
        }
        break;
    case 10:  LRET(mprotect((void *)a0, a1, (int)a2)); break;
    case 11:  LRET(munmap((void *)a0, a1)); break;
    case 12:  ret = -12; break;                       /* brk: no heap growth this way */
    case 16:  ret = -25; break;                       /* ioctl: ENOTTY */
    case 17:  LRET(pread((int)a0, (void *)a1, a2, a3)); break;
    case 18:  LRET(pwrite((int)a0, (const void *)a1, a2, a3)); break;
    case 19:  LRET(readv((int)a0, (const struct iovec *)a1, (int)a2)); break;
    case 20:  LRET(writev((int)a0, (const struct iovec *)a1, (int)a2)); break;
    case 21:  LRET(access(lnx_path((const char *)a0, pb, sizeof(pb)), (int)a1)); break;
    case 24:  ret = 0; sched_yield(); break;
    case 28:  ret = 0; break;                         /* madvise: hint */
    case 32:  LRET(dup((int)a0)); break;
    case 33:  LRET(dup2((int)a0, (int)a1)); break;
    case 35:  LRET(nanosleep((const struct timespec *)a0, (struct timespec *)a1)); break;
    case 39:  ret = getpid(); break;
    case 60:  thr_exit(NULL); ret = 0; break;         /* exit: this thread */
    case 72:                                          /* fcntl */
        switch (a1)
        {
        case 0: LRET(fcntl((int)a0, F_DUPFD, (int)a2)); break;
        case 1: LRET(fcntl((int)a0, F_GETFD)); break;
        case 2: LRET(fcntl((int)a0, F_SETFD, (int)a2)); break;
        case 3: LRET(fcntl((int)a0, F_GETFL)); break;
        case 4: LRET(fcntl((int)a0, F_SETFL, lnx_oflags(a2))); break;
        case 1030: LRET(fcntl((int)a0, F_DUPFD_CLOEXEC, (int)a2)); break;
        case 1033: LRET(fcntl((int)a0, F_ADD_SEALS, (int)a2)); break;
        case 1034: LRET(fcntl((int)a0, F_GET_SEALS)); break;
        default: ret = -22; break;
        }
        break;
    case 89:  if (proc_fd_link((const char *)a0, (char *)a1, a2, &ret)) break;
              LRET(readlink(lnx_path((const char *)a0, pb, sizeof(pb)), (char *)a1, a2)); break;
    case 96:  LRET(gettimeofday((struct timeval *)a0, NULL)); break;
    case 102: ret = getuid(); break;
    case 104: ret = getgid(); break;
    case 107: ret = geteuid(); break;
    case 108: ret = getegid(); break;
    case 110: ret = getppid(); break;
    case 186: { long tid; thr_self(&tid); ret = tid; break; }
    case 202:                                         /* futex: WAIT 0 / WAKE 1 (PRIVATE 128 ignored) */
        switch (a1 & 0x7f)
        {
        case 0: LRET(_umtx_op((void *)a0, UMTX_OP_WAIT_UINT_PRIVATE, (unsigned long)(unsigned int)a2, NULL, (void *)a3)); break;
        case 1: LRET(_umtx_op((void *)a0, UMTX_OP_WAKE_PRIVATE, a2, NULL, NULL)); break;
        default: ret = -38; break;
        }
        break;
    case 228:
        if ((fl = lnx_clockid(a0)) == -1) { ret = -22; break; }
        LRET(clock_gettime(fl, (struct timespec *)a1));
        break;
    case 229:
        if ((fl = lnx_clockid(a0)) == -1) { ret = -22; break; }
        LRET(clock_getres(fl, (struct timespec *)a1));
        break;
    case 231: _exit((int)a0); break;                  /* exit_group */
    case 257: if (proc_fake_open((const char *)a1, a2, &ret)) break;
              LRET(openat(a0 == -100 ? AT_FDCWD : (int)a0, lnx_path((const char *)a1, pb, sizeof(pb)), lnx_oflags(a2), (int)a3)); break;
    case 262:
        if (proc_fake_stat((const char *)a1, (struct lnx_stat *)a2, &ret)) break;
        ret = put_stat(fstatat(a0 == -100 ? AT_FDCWD : (int)a0, lnx_path((const char *)a1, pb, sizeof(pb)), &st,
                               ((a3 & 0x100) ? AT_SYMLINK_NOFOLLOW : 0) | ((a3 & 0x1000) ? AT_EMPTY_PATH : 0)),
                       &st, (struct lnx_stat *)a2);
        break;
    case 267: if (proc_fd_link((const char *)a1, (char *)a2, a3, &ret)) break;
              LRET(readlinkat(a0 == -100 ? AT_FDCWD : (int)a0, lnx_path((const char *)a1, pb, sizeof(pb)), (char *)a2, a3)); break;
    case 318: LRET(getrandom((void *)a0, a1, (unsigned int)a2 & 3)); break;
    /* our memfd_create (FreeBSD's memfd_create@FBSD_1.6 + name note): a plain
     * memfd_create() call here could bind to libc6-shim's aborting stub */
    case 319: LRET(memfd_create_impl((const char *)a0, (unsigned int)a1 & 3)); break;
    case 61:  /* wait4, 62 kill, 101 ptrace: netfix's Linux translation */
    case 62:
    case 101:
        load_netfix();
        if (nr == 61 && nf_wait4_raw) ret = nf_wait4_raw(a0, a1, a2, a3);
        else if (nr == 101 && nf_ptrace_raw) ret = nf_ptrace_raw(a0, a1, a2, a3);
        else if (nr == 62 && nf_kill) LRET(nf_kill((int)a0, (int)a1));
        else ret = -38;
        break;
    /* file name calls (PLAN 80), as ntdll's emulator */
    case 82:  LRET(rename((const char *)a0, (const char *)a1)); break;
    case 83:  LRET(mkdir((const char *)a0, (mode_t)a1)); break;
    case 84:  LRET(rmdir((const char *)a0)); break;
    case 87:  LRET(unlink((const char *)a0)); break;
    case 263: LRET(unlinkat(a0 == -100 ? AT_FDCWD : (int)a0, (const char *)a1, (a2 & 0x200) ? AT_REMOVEDIR : 0)); break;
    case 63:  lnx_uname((char *)a0); ret = 0; break;   /* uname, as ntdll answers */
    default:  ret = -38; lnx_not_emulated = 1; break; /* ENOSYS: logged below */
    }
    (void)a4; (void)a5;
    if (!lnx_quiet)
    {
        /* the path of path-taking calls, to see which files the module reads */
        const char *path = (nr == 2 || nr == 4 || nr == 6 || nr == 21 || nr == 89) ? (const char *)a0
                         : (nr == 257 || nr == 262 || nr == 267) ? (const char *)a1 : NULL;
        say("eac-libc child: Linux syscall %ld (%#lx, %#lx, %#lx, %#lx) = %ld%s%s%s\n", nr, a0, a1, a2, a3, ret,
            ret == -38 ? " (not emulated)" : "", path ? " path " : "", path ? path : "");
    }
    return ret;
}

/* The mapping holding `addr`: its range and whether it is a FreeBSD file
 * (vnode with a path) rather than the module (memfd / anonymous). */
static int find_mapping(uintptr_t addr, uintptr_t *start, uintptr_t *end)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, getpid() };
    size_t len = sizeof(vmmap_buf);
    char *p;

    if (sysctl(mib, 4, vmmap_buf, &len, NULL, 0) == -1) return -1;
    for (p = vmmap_buf; p < vmmap_buf + len; )
    {
        struct kinfo_vmentry *k = (struct kinfo_vmentry *)p;
        if (k->kve_structsize <= 0) break;
        p += k->kve_structsize;
        if (addr < k->kve_start || addr >= k->kve_end) continue;
        *start = k->kve_start;
        *end = k->kve_end;
        return k->kve_type == KVME_TYPE_VNODE && k->kve_path[0] == '/' && strncmp(k->kve_path, "/proc/", 6);
    }
    return 0;
}

static void child_sigsys(int sig, siginfo_t *si, void *ctx)
{
    mcontext_t *m = &((ucontext_t *)ctx)->uc_mcontext;
    uintptr_t at = (uintptr_t)si->si_addr, start = 0, end = 0;
    int e = errno, bsd;

    (void)sig;
    if (si->si_code != WINESUD_SI_CODE) return;       /* FreeBSD's own ENOSYS */
    bsd = find_mapping(at, &start, &end);
    if (bsd == 1)
    {
        /* FreeBSD code we had not listed (loaded after the setup): allow it
         * and run the syscall again; if the list is full, run it here.  The
         * list is shared by all threads (each has its own copy in the
         * kernel), so it is changed under a lock; a range another thread
         * already added is just applied to this thread. */
        struct winesud_args mine;
        unsigned int i;
        int have = 0, ok;

        while (__atomic_test_and_set(&sud_lock, __ATOMIC_ACQUIRE)) ;
        for (i = 0; i < sud.nranges; i++)
            if (sud.ranges[i].start <= at && at - sud.ranges[i].start < sud.ranges[i].len) have = 1;
        if (!have && sud.nranges < WINESUD_MAX_RANGES)
        {
            sud.ranges[sud.nranges].start = start;
            sud.ranges[sud.nranges].len = end - start;
            sud.nranges++;
            have = 1;
        }
        mine = sud;
        __atomic_clear(&sud_lock, __ATOMIC_RELEASE);
        if (have)
        {
            ok = ioctl(sud_fd, WINESUD_IOC_ON, &mine) == 0;
            if (ok) { m->mc_rip -= 2; errno = e; return; }
        }
        {
            long r = __syscall(m->mc_rax, m->mc_rdi, m->mc_rsi, m->mc_rdx, m->mc_r10, m->mc_r8, m->mc_r9);
            if (r == -1) { m->mc_rax = errno; m->mc_rflags |= PSL_C; }
            else { m->mc_rax = r; m->mc_rflags &= ~PSL_C; }
        }
        errno = e;
        return;
    }
    m->mc_rax = child_linux_syscall(m->mc_rax, m->mc_rdi, m->mc_rsi, m->mc_rdx, m->mc_r10, m->mc_r8, m->mc_r9);
    errno = e;
}

/* PF_X segments of every object mapped now -> sud.ranges (merged by
 * closing the smallest gaps when there are more than fit, leaving one
 * slot free for an object loaded later). */
static int collect_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    int i;
    (void)size; (void)data;
    for (i = 0; i < info->dlpi_phnum; i++)
    {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        uint64_t lo, hi;
        unsigned int j;
        if (ph->p_type != PT_LOAD || !(ph->p_flags & PF_X)) continue;
        lo = (info->dlpi_addr + ph->p_vaddr) & ~(uint64_t)4095;
        hi = (info->dlpi_addr + ph->p_vaddr + ph->p_memsz + 4095) & ~(uint64_t)4095;
        if (sud.nranges == WINESUD_MAX_RANGES - 1)
        {
            /* full: merge the new range into the nearest one */
            unsigned int best = 0; uint64_t gap = ~0ull;
            for (j = 0; j < sud.nranges; j++)
            {
                uint64_t s = sud.ranges[j].start, e = s + sud.ranges[j].len;
                uint64_t g = hi <= s ? s - hi : lo >= e ? lo - e : 0;
                if (g < gap) { gap = g; best = j; }
            }
            {
                uint64_t s = sud.ranges[best].start, e = s + sud.ranges[best].len;
                if (lo < s) s = lo;
                if (hi > e) e = hi;
                sud.ranges[best].start = s; sud.ranges[best].len = e - s;
            }
            continue;
        }
        sud.ranges[sud.nranges].start = lo;
        sud.ranges[sud.nranges].len = hi - lo;
        sud.nranges++;
    }
    return 0;
}

/* For Wine's ntdll (sigsys_handler): once Wine runs in the game process,
 * its SIGSYS handler replaces ours for every thread, but the threads EAC's
 * module started before that are not Wine threads (no TEB).  ntdll passes
 * their SIGSYS here, and they keep the handling they had (PLAN 70). */
EXPORT void eac_child_sigsys(int sig, siginfo_t *si, void *ctx)
{
    child_sigsys(sig, si, ctx);
}

static void child_mode_start(void)
{
    struct sigaction sa;

    if (child_on) return;
    if ((sud_fd = open("/dev/winesud", O_RDWR | O_CLOEXEC)) == -1)
    {
        say("eac-libc child: no /dev/winesud (%d); module syscalls not handled\n", errno);
        return;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = child_sigsys;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSYS, &sa, NULL);
    memset(&sud, 0, sizeof(sud));
    dl_iterate_phdr(collect_cb, NULL);
    sud.selector = 0;                                 /* no selector: block all outside the ranges */
    if (ioctl(sud_fd, WINESUD_IOC_ON, &sud) == -1)
    {
        say("eac-libc child: WINESUD_IOC_ON failed (%d)\n", errno);
        return;
    }
    child_on = 1;
    say("eac-libc child: Linux syscall handling on for the module (%u allowed ranges)\n", sud.nranges);
}

/* Code ranges of the module just loaded (for eac_set_hooks later). */
static int remember_cb(struct dl_phdr_info *info, size_t size, void *base)
{
    int i;
    (void)size;
    if (info->dlpi_addr != (uintptr_t)base) return 0;
    for (i = 0; i < info->dlpi_phnum && n_mod_ranges < 16; i++)
    {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type == PT_LOAD && (ph->p_flags & PF_X))
        {
            mod_ranges[n_mod_ranges].start = info->dlpi_addr + ph->p_vaddr;
            mod_ranges[n_mod_ranges].end = info->dlpi_addr + ph->p_vaddr + ph->p_memsz;
            n_mod_ranges++;
        }
    }
    return 1;
}

/* glibc's memfd_create (GLIBC_2.27) for the EAC module: libc6-shim has
 * only a stub that aborts ("shim_memfd_create is not implemented"), and
 * EAC's module calls it in the game child right after its hardware-id
 * reads (2026-12-22, PLAN 55).  We are preloaded there, so the module
 * binds here; FreeBSD code asks for memfd_create@FBSD_1.6 and never sees
 * this one.  Linux flags CLOEXEC 1, ALLOW_SEALING 2, HUGETLB 4 are the
 * FreeBSD values; NOEXEC_SEAL 8 / EXEC 0x10 (Linux 6.3) have no FreeBSD
 * meaning and are dropped. */
/* the body is static so the stand-in's own calls (Linux syscall 319) reach
 * it directly; a call by the exported name goes through the PLT and can
 * bind to libc6-shim's aborting memfd_create stub */
static int memfd_create_impl(const char *name, unsigned int flags)
{
    static int (*fbsd)(const char *, unsigned int);

    if (!fbsd)
    {
        fbsd = (int (*)(const char *, unsigned int))dlvsym(RTLD_NEXT, "memfd_create", "FBSD_1.6");
        if (!fbsd) fbsd = (int (*)(const char *, unsigned int))dlvsym(RTLD_DEFAULT, "memfd_create", "FBSD_1.6");
        if (!fbsd) { errno = ENOSYS; return -1; }
    }
    {
        int fd = fbsd(name, flags & 7);
        memfd_note(fd, name);                       /* for readlink /proc/self/fd/N (PLAN 84) */
        return fd;
    }
}
EXPORT int eac_memfd_create(const char *name, unsigned int flags) __asm__("memfd_create");
EXPORT int eac_memfd_create(const char *name, unsigned int flags) { return memfd_create_impl(name, flags); }

/* Child mode: log the module's imported (undefined) function names from
 * its .dynsym, read from the fd EAC passed.  The module lives only in
 * EAC's memfd, so this is how we learn which glibc functions it calls and
 * can check them against libc6-shim's stubs (PLAN 55: memfd_create
 * aborted there).  Read-only; nothing is changed or saved. */
static void log_imports(int fd)
{
    ElfW(Ehdr) eh;
    ElfW(Shdr) sh[128];
    char line[1100], *strs = NULL;
    ElfW(Sym) *syms = NULL;
    size_t nsyms = 0, len = 0, i;
    int k, total = 0;

    if (pread(fd, &eh, sizeof(eh), 0) != sizeof(eh) || memcmp(eh.e_ident, ELFMAG, SELFMAG)) return;
    if (eh.e_shnum == 0 || eh.e_shnum > 128 || eh.e_shentsize != sizeof(ElfW(Shdr))) return;
    if (pread(fd, sh, eh.e_shnum * sizeof(ElfW(Shdr)), eh.e_shoff) != (ssize_t)(eh.e_shnum * sizeof(ElfW(Shdr)))) return;
    for (k = 0; k < eh.e_shnum; k++)
    {
        if (sh[k].sh_type != SHT_DYNSYM || sh[k].sh_link >= eh.e_shnum) continue;
        if (sh[k].sh_size > (8u << 20) || sh[sh[k].sh_link].sh_size > (8u << 20)) return;
        syms = malloc(sh[k].sh_size);
        strs = malloc(sh[sh[k].sh_link].sh_size + 1);
        if (!syms || !strs) break;
        if (pread(fd, syms, sh[k].sh_size, sh[k].sh_offset) != (ssize_t)sh[k].sh_size ||
            pread(fd, strs, sh[sh[k].sh_link].sh_size, sh[sh[k].sh_link].sh_offset) != (ssize_t)sh[sh[k].sh_link].sh_size)
            break;
        strs[sh[sh[k].sh_link].sh_size] = 0;
        nsyms = sh[k].sh_size / sizeof(ElfW(Sym));
        for (i = 1; i < nsyms; i++)
        {
            const char *n;
            if (syms[i].st_shndx != SHN_UNDEF || syms[i].st_name >= sh[sh[k].sh_link].sh_size) continue;
            n = strs + syms[i].st_name;
            if (!*n) continue;
            if (len + strlen(n) + 2 > sizeof(line) - 2)
            {
                say("eac-libc child: module imports:%s\n", line);
                len = 0;
            }
            len += snprintf(line + len, sizeof(line) - len, " %s", n);
            total++;
        }
        break;
    }
    if (len) say("eac-libc child: module imports:%s\n", line);
    say("eac-libc child: module imports %d functions/objects\n", total);
    free(syms);
    free(strs);
}

static void rtld_lock_prepare(void *module_base);
static void remember_handle(void *lm, void *h);
/* Names of objects loaded from a memfd (fdlopen).  FreeBSD's rtld has no
 * path for them: link_map l_name, dl_iterate_phdr's dlpi_name and dladdr's
 * dli_fname are all NULL.  glibc reports the path given to dlopen
 * ("/proc/self/fd/N") and is never NULL there, and Linux code string-
 * compares those names (PLAN 69: EAC's game-side thread read
 * /proc/self/exe, then crashed on a NULL read).  Indexed by load base. */
static struct
{
    uintptr_t base, end;     /* load base; end of its last PT_LOAD (maps lookup) */
    char *name;              /* dlopen path, e.g. /proc/self/fd/N */
    char label[96];          /* Linux maps name: "/memfd:<name> (deleted)" */
    uint64_t dev, ino;       /* the memfd's st_dev / st_ino (fstat at dlopen) */
} named[16];
static int n_named;
static const char *name_for_base(uintptr_t base)
{
    int i, n = __atomic_load_n(&n_named, __ATOMIC_ACQUIRE);
    for (i = 0; i < n; i++) if (named[i].base == base) return named[i].name;
    return NULL;
}

/* For /proc/self/maps (PLAN 85): the memfd object's mapped range, its
 * Linux name and fstat identity, taken at dlopen time (the maps generator
 * may run in a signal handler, where dl_iterate_phdr could deadlock). */
static int load_end_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    uintptr_t *v = data;   /* v[0] base in, v[1] end out */
    int i;
    (void)size;
    if (info->dlpi_addr != v[0]) return 0;
    for (i = 0; i < info->dlpi_phnum; i++)
        if (info->dlpi_phdr[i].p_type == PT_LOAD)
        {
            uintptr_t e = info->dlpi_addr + info->dlpi_phdr[i].p_vaddr + info->dlpi_phdr[i].p_memsz;
            if (e > v[1]) v[1] = e;
        }
    return 1;
}
static void named_maps_info(int i, const char *path)
{
    uintptr_t v[2] = { named[i].base, 0 };
    struct stat st;
    long r;
    int fd = proc_fd(path);

    dl_iterate_phdr(load_end_cb, v);
    named[i].end = v[1];
    if (fd >= 0 && proc_fd_link(path, named[i].label, sizeof(named[i].label) - 1, &r) && r > 0)
        named[i].label[r] = 0;
    else
        named[i].label[0] = 0;
    if (fd >= 0 && fstat(fd, &st) == 0) { named[i].dev = st.st_dev; named[i].ino = st.st_ino; }
}

/* "/proc/self/maps", "/proc/thread-self/maps", "/proc/<pid>/maps" -> pid */
static int maps_path(const char *p, pid_t *pid)
{
    char *end;
    long n;

    if (!p || strncmp(p, "/proc/", 6)) return 0;
    p += 6;
    if (!strcmp(p, "self/maps") || !strcmp(p, "thread-self/maps")) { *pid = getpid(); return 1; }
    n = strtol(p, &end, 10);
    if (end == p || strcmp(end, "/maps") || n <= 0) return 0;
    *pid = (pid_t)n;
    return 1;
}

/*
 * /proc/<pid>/maps as Linux writes it (fs/proc/task_mmu.c), from the
 * kernel's map (KERN_PROC_VMMAP, what procstat -v prints), into a memfd at
 * offset 0.  FreeBSD's linprocfs differs from Linux in ways a Linux reader
 * can notice: device always 00:00, addresses zero-padded to 16 digits,
 * anonymous memory with the object offset, no [stack], memfd mappings
 * without their "/memfd:<name> (deleted)" name.  Here:
 *   start-end perms offset major:minor inode [pad to column 73] name
 *  - addresses %08lx (Linux), perms with p/s (shared: no copy-on-write
 *    and a vnode or shared-memory object);
 *  - files: offset, the file's st_dev as glibc's major()/minor() decode it
 *    (libc6-shim and our stat() hand out FreeBSD's st_dev unchanged, so a
 *    maps line and a stat() of the same file agree), inode, path;
 *  - anonymous: offset 0, 00:00 0; the main thread stack "[stack]";
 *  - memfd objects the stand-in loaded: "/memfd:<name> (deleted)" and the
 *    memfd's own device/inode;
 *  - "libc" in any path except our stand-in is written "lib_c" (as ntdll's
 *    faked maps has done since PLAN 14: EAC takes the first libc-looking
 *    object as glibc).
 * Buffers come from mmap: this runs inside the SIGSYS handler too.
 * Returns the fd or -errno (Linux).  Exported for ntdll (eac_proc_maps_fd).
 */
static long proc_maps_fd(pid_t pid, long lflags)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid };
    size_t len = 0, rawcap, cap, out = 0;
    char *raw, *text, *p;
    int fd, self = pid == getpid();
    /* PLAN 100: after the EOS SDK is mapped EAC reads this file and never
     * patches EOS.  Log (fd 2, write() only: signal handler) the lines that
     * cover the EOS image, for the first two reads that contain it. */
    static int eos_logged;
    unsigned long eos_lo = 0;
    size_t eos_first = 0;

    if (sysctl(mib, 4, NULL, &len, NULL, 0) == -1) return errno == ESRCH ? -2 : -lnx_errno(errno);
    rawcap = len = len * 4 / 3 + 4096;          /* the map can grow meanwhile */
    raw = mmap(NULL, rawcap, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (raw == MAP_FAILED) return -12;
    if (sysctl(mib, 4, raw, &len, NULL, 0) == -1) { munmap(raw, rawcap); return -lnx_errno(errno); }
    cap = len + 65536;                          /* one ~150 byte line per ~1.3 KB record */
    text = mmap(NULL, cap, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (text == MAP_FAILED) { munmap(raw, rawcap); return -12; }

    for (p = raw; p < raw + len; )
    {
        struct kinfo_vmentry *kve = (struct kinfo_vmentry *)p;
        char hidden[PATH_MAX], shmname[64];
        const char *name = "";
        unsigned long off = 0, ino = 0;
        uint64_t dev = 0;
        int shared = 0, n, i, w;

        if (kve->kve_structsize <= 0) break;
        p += kve->kve_structsize;
        if (kve->kve_type == KVME_TYPE_GUARD) continue;      /* Linux shows no guard entries */
        if (kve->kve_type == KVME_TYPE_VNODE)
        {
            name = lnx_view_path(kve->kve_path);     /* no /compat/linux prefix (PLAN 138) */
            off = (unsigned long)kve->kve_offset;
            dev = kve->kve_vn_fsid;
            ino = (unsigned long)kve->kve_vn_fileid;
            shared = !(kve->kve_flags & KVME_FLAG_COW);
        }
        else if (kve->kve_flags & (KVME_FLAG_POSIXSHM | KVME_FLAG_SYSVSHM))
        {
            shared = !(kve->kve_flags & KVME_FLAG_COW);
            off = (unsigned long)kve->kve_offset;
            for (i = 0; self && i < __atomic_load_n(&n_named, __ATOMIC_ACQUIRE); i++)
                if (named[i].label[0] && kve->kve_start >= named[i].base && kve->kve_start < named[i].end)
                {
                    name = named[i].label;
                    dev = named[i].dev;
                    ino = (unsigned long)named[i].ino;
                }
            if (!*name && !strncmp(kve->kve_path, "memfd:", 6))   /* patched kernel names it (PLAN 88) */
            {
                snprintf(shmname, sizeof(shmname), "/%s (deleted)", kve->kve_path);
                name = shmname;
            }
            if (!*name && self && (kve->kve_flags & KVME_FLAG_POSIXSHM) && shm_name_at(kve->kve_start, shmname, sizeof(shmname), &dev, &ino))
                name = shmname;
            if (!*name) name = (kve->kve_flags & KVME_FLAG_SYSVSHM) ? "/SYSV00000000 (deleted)" : "/memfd: (deleted)";
        }
        else if (kve->kve_flags & KVME_FLAG_GROWS_DOWN)
            name = "[stack]";
        if (strstr(name, "libc") && !strstr(name, "/eac-glibc/"))
        {
            const char *src;
            char *dst;
            for (src = name, dst = hidden; *src && dst < hidden + sizeof(hidden) - 6; )
            {
                if (!strncmp(src, "libc", 4)) { memcpy(dst, "lib_c", 5); dst += 5; src += 4; }
                else *dst++ = *src++;
            }
            *dst = 0;
            name = hidden;
        }
        n = snprintf(text + out, cap - out, "%08lx-%08lx %c%c%c%c %08lx %02x:%02x %lu ",
                     (unsigned long)kve->kve_start, (unsigned long)kve->kve_end,
                     (kve->kve_protection & KVME_PROT_READ) ? 'r' : '-',
                     (kve->kve_protection & KVME_PROT_WRITE) ? 'w' : '-',
                     (kve->kve_protection & KVME_PROT_EXEC) ? 'x' : '-',
                     shared ? 's' : 'p', off,
                     (unsigned)(((dev >> 8) & 0xfff) | ((unsigned)(dev >> 32) & ~0xfffu)),   /* glibc major() */
                     (unsigned)((dev & 0xff) | ((unsigned)(dev >> 12) & ~0xffu)),            /* glibc minor() */
                     ino);
        if (n < 0 || (size_t)n >= cap - out) break;
        if (*name)
        {
            /* Linux: seq_setwidth(25 + 6 * sizeof(void *) - 1) then seq_pad(' '):
             * the name starts in column 73 */
            for (w = n - 1; w < 72 && out + n < cap - 1; w++) text[out + n++] = ' ';
            i = snprintf(text + out + n, cap - out - n, "%s", name);
            if (i < 0 || (size_t)i >= cap - out - n) break;
            n += i;
        }
        if (out + n + 1 >= cap) break;
        text[out + n++] = '\n';
        if (self && eos_logged < 2)
        {
            if (!eos_lo && (strstr(name, "eossdk") || strstr(name, "EOSSDK"))) { eos_lo = kve->kve_start; eos_first = out; }
            if (eos_lo && (unsigned long)kve->kve_start >= eos_lo + 0x1400000 && eos_first != (size_t)-1)
            {
                static const char hd[] = "eac-libc: maps lines over the EOS SDK image:\n";
                (void)!write(2, hd, sizeof(hd) - 1);
                (void)!write(2, text + eos_first, out - eos_first);
                eos_first = (size_t)-1;
                eos_logged++;
            }
        }
        out += n;
    }

    fd = memfd_create_impl("proc-maps", (lflags & 0x80000) ? MFD_CLOEXEC : 0);
    if (fd != -1)
    {
        char lnk[64];
        snprintf(lnk, sizeof(lnk), "/proc/%d/maps", (int)pid);
        memfd_note_path(fd, lnk);                 /* readlink of this fd: the Linux path */
        if (write(fd, text, out) != (ssize_t)out || lseek(fd, 0, SEEK_SET) == -1) { close(fd); fd = -1; }
    }
    munmap(text, cap);
    munmap(raw, rawcap);
    return fd == -1 ? -lnx_errno(errno) : fd;
}
EXPORT long eac_proc_maps_fd(int pid, long lflags) { return proc_maps_fd((pid_t)pid, lflags); }
EXPORT void *eac_dlopen(const char *path, int mode) __asm__("dlopen");
EXPORT void *eac_dlopen(const char *path, int mode)
{
    int fd = proc_fd(path);
    struct link_map *lm;
    void *h;

    /* No hooks: Wine's ntdll has not started in this process (EAC's game
     * child at its entry point, PLAN 53): handle the module's syscalls here. */
    if (fd >= 0 && !hooks.loading) child_mode_start();
    if (hooks.loading) hooks.loading(1);
    /* fdlopen() maps the object from an open fd: what Linux's dlopen of
     * /proc/self/fd/N amounts to.  It does not need fdescfs. */
    /* The module from a memfd is bound at load (RTLD_NOW): its hooks run
     * inside rtld's locked sections (r_debug_state), where a lazy PLT
     * lookup would wait on the bind lock its own thread holds (PLAN 61). */
    if (fd >= 0) h = fdlopen(fd, (bsd_mode(mode) & ~RTLD_LAZY) | RTLD_NOW);
    else h = real_dlopen(path, bsd_mode(mode));
    if (hooks.loading) hooks.loading(0);
    if (fd >= 0 && child_on && h && dlinfo(h, RTLD_DI_LINKMAP, &lm) == 0)
        dl_iterate_phdr(remember_cb, (void *)lm->l_addr);
    if (fd >= 0 && !hooks.loading)
        say("eac-libc child: dlopen(%s, %#x) = %p%s%s\n", path, mode, h, h ? "" : " ", h ? "" : real_dlerror());
    if (fd >= 0 && !hooks.loading) log_imports(fd);
    if (fd >= 0 && child_on && h && dlinfo(h, RTLD_DI_LINKMAP, &lm) == 0)
        rtld_lock_prepare((void *)lm->l_addr);

    if (h && hooks.add_range && dlinfo(h, RTLD_DI_LINKMAP, &lm) == 0)
        dl_iterate_phdr(add_ranges_cb, (void *)lm->l_addr);
    /* glibc's dlopen returns the object's struct link_map, and Linux code
     * reads it as one (handle->l_addr, ->l_name, ->l_next).  FreeBSD's
     * handle is rtld's Obj_Entry, whose first fields are a magic number and
     * list links: read as a link_map they are garbage (PLAN 69).  Return the
     * link_map; dlsym/dlclose map it back (handle_from_linkmap). */
    if (h && dlinfo(h, RTLD_DI_LINKMAP, &lm) == 0 && lm)
    {
        if (fd >= 0 && !lm->l_name && path && !name_for_base((uintptr_t)lm->l_addr))
        {
            int i = __atomic_load_n(&n_named, __ATOMIC_ACQUIRE);
            char *nm = strdup(path);
            if (nm && i < 16)
            {
                named[i].base = (uintptr_t)lm->l_addr;
                named[i].name = nm;
                named_maps_info(i, path);
                __atomic_store_n(&n_named, i + 1, __ATOMIC_RELEASE);
                lm->l_name = nm;   /* rtld itself uses obj->path, not linkmap.l_name */
            }
        }
        if (child_on) say("eac-libc child: dlopen(%s) handle %p -> link_map %p\n", path ? path : "(main)", h, (void *)lm);
        remember_handle(lm, h);
        return lm;
    }
    return h;
}

/* glibc handles are struct link_map pointers: Linux code may pass an entry
 * of r_debug.r_map / dlinfo(RTLD_DI_LINKMAP) / dl_iterate_phdr's list
 * straight to dlsym.  FreeBSD handles are rtld's Obj_Entry (its link_map is
 * a member, not at offset 0), so FreeBSD's dlsym rejects that pointer and
 * returns NULL ("Invalid shared object handle").  Map a link_map pointer to
 * the FreeBSD handle of the same object (PLAN 69: the game-side module
 * crashed on a NULL read right after Wine's ntdll.so loaded); anything
 * else is passed on unchanged. */
/* link_map -> FreeBSD handle for every object our dlopen returned.  Needed
 * for objects without a reopenable path: the module comes from a memfd
 * (fdlopen), so dlopen(l_name, RTLD_NOLOAD) cannot find it again. */
static struct { void *lm, *h; } given[64];
static volatile char given_lock;
static void remember_handle(void *lm, void *h)
{
    int i, slot = -1;
    while (__atomic_test_and_set(&given_lock, __ATOMIC_ACQUIRE)) ;
    for (i = 0; i < 64; i++)
    {
        if (given[i].lm == lm) { slot = i; break; }
        if (slot < 0 && !given[i].lm) slot = i;
    }
    if (slot >= 0) { given[slot].lm = lm; given[slot].h = h; }
    __atomic_clear(&given_lock, __ATOMIC_RELEASE);
}
static void *given_handle(void *lm)
{
    void *h = NULL;
    int i;
    while (__atomic_test_and_set(&given_lock, __ATOMIC_ACQUIRE)) ;
    for (i = 0; i < 64; i++) if (given[i].lm == lm) { h = given[i].h; break; }
    __atomic_clear(&given_lock, __ATOMIC_RELEASE);
    return h;
}

static void *handle_from_linkmap(void *h)
{
    struct link_map *lm = NULL, *p;
    void *main_h, *g;

    if ((g = given_handle(h))) return g;
    main_h = real_dlopen(NULL, RTLD_LAZY);

    if (!main_h || dlinfo(main_h, RTLD_DI_LINKMAP, &lm) || !lm) return h;
    while (lm->l_prev) lm = lm->l_prev;                     /* list head = main program */
    for (p = lm; p; p = p->l_next)
    {
        if ((void *)p != h) continue;
        if (p == lm) return main_h;
        if (p->l_name && *p->l_name)
        {
            void *o = real_dlopen(p->l_name, RTLD_LAZY | RTLD_NOLOAD);
            if (o) return o;
        }
        return h;
    }
    return h;
}

EXPORT void *eac_dlsym(void *handle, const char *name) __asm__("dlsym");
EXPORT void *eac_dlsym(void *handle, const char *name)
{
    void *h = bsd_handle(handle), *r;

    if (h != RTLD_DEFAULT && h != RTLD_NEXT && h != RTLD_SELF)
    {
        void *mapped = handle_from_linkmap(h);
        if (mapped != h) say("eac-libc: dlsym handle %p is a link_map -> %p (%s)\n", h, mapped, name ? name : "?");
        h = mapped;
    }
    r = real_dlsym(h, name);
    /* Diagnostics for the game side (PLAN 69): every lookup the module makes
     * in child mode, and any failed lookup elsewhere. */
    if (!r || child_on)
        say("eac-libc%s: dlsym(%p, %s) = %p%s%s\n", child_on ? " child" : "", handle, name ? name : "(null)", r,
            r ? "" : " ", r ? "" : real_dlerror());
    return r;
}

EXPORT char *eac_dlerror(void) __asm__("dlerror");
EXPORT char *eac_dlerror(void)
{
    return real_dlerror();
}

EXPORT int eac_dlclose(void *handle) __asm__("dlclose");
EXPORT int eac_dlclose(void *handle)
{
    return real_dlclose(handle_from_linkmap(handle));
}

/* glibc-private names some loaders prefer. */
EXPORT void *__libc_dlopen_mode(const char *path, int mode)
{
    return eac_dlopen(path, mode);
}

EXPORT void *__libc_dlsym(void *handle, const char *name)
{
    return eac_dlsym(handle, name);
}

EXPORT int __libc_dlclose(void *handle)
{
    return eac_dlclose(handle);
}

static void replay_module_ranges(void)
{
    int i;
    for (i = 0; i < n_mod_ranges && hooks.add_range; i++)
        hooks.add_range(mod_ranges[i].start, mod_ranges[i].end);
    if (n_mod_ranges) say("eac-libc: handed %d module code ranges to ntdll\n", n_mod_ranges);
}

/*
 * glibc functions EAC's Linux module imports that libc6-shim has only as
 * stubs that abort (2026-12-22, PLAN 55-56: "shim_memfd_create is not
 * implemented", then an assertion on Linux mmap flags in shim_mmap64_impl).
 * Found by comparing the module's import list (log_imports) with the
 * shim's 84-byte "print + backtrace + abort" functions.
 *
 * Each is defined under a *hidden* glibc version only (".symver x,
 * name@GLIBC_...", one @): a module asking for name@GLIBC_x binds here
 * (we are preloaded in EAC's game child), while unversioned and
 * FreeBSD-versioned references, including this file's own calls to
 * mmap()/stat()/fstat(), still go to FreeBSD libc.  Results follow glibc:
 * -1 and errno set; errno is written as the Linux number (the shim's
 * __errno_location is FreeBSD's errno variable itself, no translation).
 */
#include <locale.h>
#include <wchar.h>
#include <wctype.h>
#include <langinfo.h>

#define GLIBC_VER(cname, sym) __asm__(".symver " #cname ", " sym)

static int set_lnx_errno(void) { errno = lnx_errno(errno); return -1; }

/* EAC_LIBC_TRACE=1 in the game's environment: log the file mappings and
 * mprotect calls that pass through the glibc functions EAC hooks (Proton 68
 * step 1, PLAN 132).  Read once; off by default. */
static int map_trace_on(void)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("EAC_LIBC_TRACE"); on = e && *e == '1'; }
    return on;
}

/* mmap: Linux flags -> FreeBSD; hints with no FreeBSD meaning (GROWSDOWN,
 * DENYWRITE, EXECUTABLE, LOCKED, NORESERVE, POPULATE, NONBLOCK, STACK,
 * HUGETLB + size bits, SYNC) are dropped instead of aborting. */
static void *glibc_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    int fl = (flags & 3) == 3 ? MAP_SHARED : (flags & 3);  /* SHARED_VALIDATE = SHARED */
    void *m;

    if (flags & 0x10) fl |= MAP_FIXED;
    if (flags & 0x20) fl |= MAP_ANON;
    if (flags & 0x40) fl |= MAP_32BIT;
    if (flags & 0x100000) fl |= MAP_FIXED | MAP_EXCL;    /* FIXED_NOREPLACE */
    m = mmap(addr, len, prot & 7, fl, (fl & MAP_ANON) ? -1 : fd, off);
    if (m == MAP_FAILED) set_lnx_errno();
    if (map_trace_on() && !(fl & MAP_ANON))
    {
        /* Proton 68 step 1 (PLAN 132): every file mapping that reached the
         * glibc mmap EAC hooks: Wine's PE images go through here. */
        struct kinfo_file kf;
        kf.kf_structsize = sizeof(kf);
        if (fcntl(fd, F_KINFO, &kf) != 0) kf.kf_path[0] = 0;
        say("eac-trace mmap(%p, %#zx, prot %#x, flags %#x, fd %d %s, off %#jx) = %p\n",
            addr, len, prot, flags, fd, kf.kf_path, (uintmax_t)off, m);
    }
    return m;
}
EXPORT void *glibc_mmap_225(void *a, size_t l, int p, int f, int fd, off_t o) { return glibc_mmap(a, l, p, f, fd, o); }
/* glibc: mmap64 is the same function (same address) as mmap on x86-64 */
EXPORT void *glibc_mmap64_225(void *a, size_t l, int p, int f, int fd, off_t o) __attribute__((alias("glibc_mmap_225")));
GLIBC_VER(glibc_mmap_225, "mmap@GLIBC_2.2.5");
GLIBC_VER(glibc_mmap64_225, "mmap64@GLIBC_2.2.5");

/*
 * pread/pread64, mprotect, munmap under glibc's names (PLAN 90).  EAC's
 * in-game module hooks glibc functions it finds by name in the object it
 * takes for glibc (this stand-in): so far it hooked only mmap.  Wine reads
 * a PE section whose file offset is not page-aligned (eossdk's .text at
 * +0x400) with mprotect + pread instead of mmap, and those went straight to
 * FreeBSD's libc, where no hook can see them; on Linux they are glibc's.
 * ntdll now calls these for that path; if EAC's list has them, it can hook
 * them here.  pread64 is the same function as pread, as in glibc.
 */
EXPORT long glibc_pread(int fd, void *buf, size_t n, off_t off)
{
    long r = pread(fd, buf, n, off);
    if (r == -1) set_lnx_errno();
    return r;
}
EXPORT long glibc_pread64(int fd, void *buf, size_t n, off_t off) __attribute__((alias("glibc_pread")));
EXPORT int glibc_mprotect(void *addr, size_t len, int prot)
{
    /* Linux PROT_GROWSDOWN/GROWSUP (0x01000000/0x02000000) have no meaning here */
    int r = mprotect(addr, len, prot & 7);
    if (r == -1) set_lnx_errno();
    if (map_trace_on())     /* PLAN 132: does EAC ever unlock a Windows DLL page? */
        say("eac-trace mprotect(%p, %#zx, %#x) = %d caller %p\n",
            addr, len, prot, r, __builtin_return_address(0));
    return r;
}
EXPORT int glibc_munmap(void *addr, size_t len)
{
    int r = munmap(addr, len);
    if (r == -1) set_lnx_errno();
    return r;
}
GLIBC_VER(glibc_pread, "pread@GLIBC_2.2.5");
GLIBC_VER(glibc_pread64, "pread64@GLIBC_2.2.5");
GLIBC_VER(glibc_mprotect, "mprotect@GLIBC_2.2.5");
GLIBC_VER(glibc_munmap, "munmap@GLIBC_2.2.5");

/* stat family, glibc 2.33 symbols (struct stat in the Linux x86-64
 * layout; the 64 variants are the same on x86-64).  /proc and /sys paths
 * get the same treatment as the module's raw syscalls (child mode). */
static int glibc_statat(int dirfd, const char *path, struct lnx_stat *out, int lflags)
{
    char pb[1024];
    struct stat st;
    long r;

    if (path && proc_fake_stat(path, out, &r)) { if (r < 0) { errno = (int)-r; return -1; } return 0; }
    if ((lflags & 0x1000) && path && !*path) r = fstat(dirfd, &st);       /* AT_EMPTY_PATH */
    else r = fstatat(dirfd == -100 ? AT_FDCWD : dirfd, lnx_path(path, pb, sizeof(pb)), &st,
                     (lflags & 0x100) ? AT_SYMLINK_NOFOLLOW : 0);
    if (r == -1) return set_lnx_errno();
    put_stat(0, &st, out);
    return 0;
}
static int glibc_fstat(int fd, struct lnx_stat *out)
{
    struct stat st;
    if (fstat(fd, &st) == -1) return set_lnx_errno();
    put_stat(0, &st, out);
    return 0;
}
EXPORT int glibc_stat_233(const char *p, struct lnx_stat *s)    { return glibc_statat(-100, p, s, 0); }
EXPORT int glibc_stat64_233(const char *p, struct lnx_stat *s)  { return glibc_statat(-100, p, s, 0); }
EXPORT int glibc_lstat_233(const char *p, struct lnx_stat *s)   { return glibc_statat(-100, p, s, 0x100); }
EXPORT int glibc_lstat64_233(const char *p, struct lnx_stat *s) { return glibc_statat(-100, p, s, 0x100); }
EXPORT int glibc_fstat_233(int fd, struct lnx_stat *s)          { return glibc_fstat(fd, s); }
EXPORT int glibc_fstat64_233(int fd, struct lnx_stat *s)        { return glibc_fstat(fd, s); }
EXPORT int glibc_fstatat_233(int d, const char *p, struct lnx_stat *s, int f)   { return glibc_statat(d, p, s, f); }
EXPORT int glibc_fstatat64_233(int d, const char *p, struct lnx_stat *s, int f) { return glibc_statat(d, p, s, f); }
GLIBC_VER(glibc_stat_233, "stat@GLIBC_2.33");
GLIBC_VER(glibc_stat64_233, "stat64@GLIBC_2.33");
GLIBC_VER(glibc_lstat_233, "lstat@GLIBC_2.33");
GLIBC_VER(glibc_lstat64_233, "lstat64@GLIBC_2.33");
GLIBC_VER(glibc_fstat_233, "fstat@GLIBC_2.33");
GLIBC_VER(glibc_fstat64_233, "fstat64@GLIBC_2.33");
GLIBC_VER(glibc_fstatat_233, "fstatat@GLIBC_2.33");
GLIBC_VER(glibc_fstatat64_233, "fstatat64@GLIBC_2.33");

/* Locale-taking internals libstdc++ (linked into the module) calls.  The
 * glibc locale_t from the shim is not ours to read, so these use the
 * process locale, which is "C" in the game child: the same results
 * libstdc++ gets from glibc's C locale. */
EXPORT float glibc_strtof_l(const char *s, char **end, void *loc)  { (void)loc; return strtof(s, end); }
EXPORT int glibc_strcoll_l(const char *a, const char *b, void *loc) { (void)loc; return strcoll(a, b); }
EXPORT wint_t glibc_towlower_l(wint_t c, void *loc)                 { (void)loc; return towlower(c); }
EXPORT int glibc_iswctype_l(wint_t c, wctype_t t, void *loc)       { (void)loc; return iswctype(c, t); }
EXPORT size_t glibc_wcsftime_l(wchar_t *s, size_t n, const wchar_t *f, const struct tm *tm, void *loc)
{ (void)loc; return wcsftime(s, n, f, tm); }
/* glibc nl_item numbers differ from FreeBSD's: answer the C locale's
 * values for the ones libstdc++ asks (numeric, codeset), "" otherwise. */
EXPORT char *glibc_nl_langinfo_l(int item, void *loc)
{
    (void)loc;
    switch (item)
    {
    case 0x10000: return (char *)".";              /* RADIXCHAR / DECIMAL_POINT */
    case 0x10001: return (char *)"";               /* THOUSEP */
    case 14:      return (char *)"ANSI_X3.4-1968"; /* CODESET in glibc's C locale */
    default:      return (char *)"";
    }
}
/* Fortified wide-char copies: glibc aborts on overflow too. */
EXPORT wchar_t *glibc_wmemmove_chk(wchar_t *d, const wchar_t *s, size_t n, size_t dlen)
{ if (n > dlen) abort(); return wmemmove(d, s, n); }
EXPORT wchar_t *glibc_wmemset_chk(wchar_t *d, wchar_t c, size_t n, size_t dlen)
{ if (n > dlen) abort(); return wmemset(d, c, n); }
EXPORT size_t glibc_mbsnrtowcs_chk(wchar_t *d, const char **s, size_t nms, size_t len, mbstate_t *ps, size_t dlen)
{ if (d && len > dlen) abort(); return mbsnrtowcs(d, s, nms, len, ps); }
/* No message catalogs: gettext returns the original text, as glibc does
 * when no translation is installed. */
EXPORT char *glibc_bindtextdomain(const char *domain, const char *dir) { (void)dir; return (char *)domain; }
EXPORT char *glibc_dgettext(const char *domain, const char *msgid)     { (void)domain; return (char *)msgid; }
GLIBC_VER(glibc_strtof_l, "__strtof_l@GLIBC_2.2.5");
GLIBC_VER(glibc_strcoll_l, "__strcoll_l@GLIBC_2.2.5");
GLIBC_VER(glibc_towlower_l, "__towlower_l@GLIBC_2.2.5");
GLIBC_VER(glibc_iswctype_l, "__iswctype_l@GLIBC_2.2.5");
GLIBC_VER(glibc_wcsftime_l, "__wcsftime_l@GLIBC_2.3");
GLIBC_VER(glibc_nl_langinfo_l, "__nl_langinfo_l@GLIBC_2.2.5");
GLIBC_VER(glibc_wmemmove_chk, "__wmemmove_chk@GLIBC_2.4");
GLIBC_VER(glibc_wmemset_chk, "__wmemset_chk@GLIBC_2.4");
GLIBC_VER(glibc_mbsnrtowcs_chk, "__mbsnrtowcs_chk@GLIBC_2.4");
GLIBC_VER(glibc_bindtextdomain, "bindtextdomain@GLIBC_2.2.5");
GLIBC_VER(glibc_dgettext, "dgettext@GLIBC_2.2.5");

/* statx (glibc 2.28): Linux struct statx (256 bytes) from fstatat.  Also an
 * aborting stub in libc6-shim; the module's import list was cut short in
 * the _20 log, so it is covered too. */
struct lnx_statx_ts { int64_t sec; uint32_t nsec; int32_t pad; };
struct lnx_statx
{
    uint32_t mask, blksize;
    uint64_t attributes;
    uint32_t nlink, uid, gid;
    uint16_t mode, pad1;
    uint64_t ino, size, blocks, attributes_mask;
    struct lnx_statx_ts atime, btime, ctime, mtime;
    uint32_t rdev_major, rdev_minor, dev_major, dev_minor;
    uint64_t spare[14];
};
EXPORT int glibc_statx(int dirfd, const char *path, int lflags, unsigned int mask, struct lnx_statx *x)
{
    char pb[1024];
    struct stat st;
    int r;

    (void)mask;
    if ((lflags & 0x1000) && path && !*path) r = fstat(dirfd, &st);
    else r = fstatat(dirfd == -100 ? AT_FDCWD : dirfd, lnx_path(path, pb, sizeof(pb)), &st,
                     (lflags & 0x100) ? AT_SYMLINK_NOFOLLOW : 0);
    if (r == -1) return set_lnx_errno();
    memset(x, 0, sizeof(*x));
    x->mask = 0x7ff | 0x800;                       /* STATX_BASIC_STATS | STATX_BTIME */
    x->blksize = st.st_blksize; x->nlink = st.st_nlink; x->uid = st.st_uid; x->gid = st.st_gid;
    x->mode = st.st_mode; x->ino = st.st_ino; x->size = st.st_size; x->blocks = st.st_blocks;
    x->atime.sec = st.st_atim.tv_sec; x->atime.nsec = st.st_atim.tv_nsec;
    x->btime.sec = st.st_birthtim.tv_sec; x->btime.nsec = st.st_birthtim.tv_nsec;
    x->ctime.sec = st.st_ctim.tv_sec; x->ctime.nsec = st.st_ctim.tv_nsec;
    x->mtime.sec = st.st_mtim.tv_sec; x->mtime.nsec = st.st_mtim.tv_nsec;
    x->rdev_major = major(st.st_rdev); x->rdev_minor = minor(st.st_rdev);
    x->dev_major = major(st.st_dev); x->dev_minor = minor(st.st_dev);
    return 0;
}
GLIBC_VER(glibc_statx, "statx@GLIBC_2.28");
_Static_assert(sizeof(struct lnx_statx) == 256, "Linux struct statx is 256 bytes");

/* More aborting libc6-shim stubs from the module's full import list
 * (_21 log, PLAN 57): same treatment as above. */
EXPORT double glibc_strtod_l(const char *s, char **end, void *loc)            { (void)loc; return strtod(s, end); }
EXPORT long double glibc_strtold_l(const char *s, char **end, void *loc)      { (void)loc; return strtold(s, end); }
EXPORT wint_t glibc_towupper_l(wint_t c, void *loc)                            { (void)loc; return towupper(c); }
EXPORT int glibc_wcscoll_l(const wchar_t *a, const wchar_t *b, void *loc)      { (void)loc; return wcscoll(a, b); }
EXPORT size_t glibc_wcsxfrm_l(wchar_t *d, const wchar_t *s, size_t n, void *loc) { (void)loc; return wcsxfrm(d, s, n); }
EXPORT wchar_t *glibc_wmemcpy_chk(wchar_t *d, const wchar_t *s, size_t n, size_t dlen)
{ if (n > dlen) abort(); return wmemcpy(d, s, n); }
EXPORT size_t glibc_mbsrtowcs_chk(wchar_t *d, const char **s, size_t len, mbstate_t *ps, size_t dlen)
{ if (d && len > dlen) abort(); return mbsrtowcs(d, s, len, ps); }
EXPORT char *glibc_bind_textdomain_codeset(const char *domain, const char *codeset) { (void)domain; return (char *)codeset; }
GLIBC_VER(glibc_strtod_l, "__strtod_l@GLIBC_2.2.5");
GLIBC_VER(glibc_strtold_l, "strtold_l@GLIBC_2.3");
GLIBC_VER(glibc_towupper_l, "__towupper_l@GLIBC_2.2.5");
GLIBC_VER(glibc_wcscoll_l, "__wcscoll_l@GLIBC_2.2.5");
GLIBC_VER(glibc_wcsxfrm_l, "__wcsxfrm_l@GLIBC_2.2.5");
GLIBC_VER(glibc_wmemcpy_chk, "__wmemcpy_chk@GLIBC_2.4");
GLIBC_VER(glibc_mbsrtowcs_chk, "__mbsrtowcs_chk@GLIBC_2.4");
GLIBC_VER(glibc_bind_textdomain_codeset, "bind_textdomain_codeset@GLIBC_2.2.5");

/* Scheduling policies: libc6-shim knows only Linux SCHED_OTHER 0, FIFO 1
 * and RR 2 and asserts on the rest ("linux_to_native_sched_policy",
 * _21 log: EAC's module uses SCHED_BATCH 3 / SCHED_IDLE 5 for its worker
 * threads).  BATCH and IDLE are "normal, lower priority" hints on Linux:
 * here they become SCHED_OTHER and go to the shim's own function (which
 * owns the pthread_t / attr translation).  Priority ranges answer as
 * Linux does. */
/* A libc6-shim function by glibc version.  In the game child the shim is
 * loaded as the module's own dependency (not global), so RTLD_NEXT does
 * not see it: find it among the loaded objects by path. */
static int shim_path_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    if (info->dlpi_name && strstr(info->dlpi_name, "libc6-shim/libc6.so"))
    {
        snprintf((char *)data, 1024, "%s", info->dlpi_name);
        return 1;
    }
    return 0;
}
static void *shim_sym(const char *name, const char *ver)
{
    char path[1024] = "";
    void *h, *f = dlvsym(RTLD_NEXT, name, ver);

    if (f) return f;
    dl_iterate_phdr(shim_path_cb, path);
    if (!*path || !(h = real_dlopen(path, RTLD_LAZY | RTLD_NOLOAD))) return NULL;
    return dlvsym(h, name, ver);
}

static int lnx_policy_known(int p) { return p == 0 || p == 1 || p == 2; }
static int lnx_policy_hint(int p)  { return p == 3 || p == 5; }      /* BATCH, IDLE */

EXPORT int glibc_sched_get_priority_max(int policy)
{
    if (policy == 1 || policy == 2) return 99;
    if (policy == 0 || lnx_policy_hint(policy)) return 0;
    errno = 22;                                     /* EINVAL (DEADLINE 6, unknown) */
    return -1;
}
EXPORT int glibc_sched_get_priority_min(int policy)
{
    if (policy == 1 || policy == 2) return 1;
    if (policy == 0 || lnx_policy_hint(policy)) return 0;
    errno = 22;
    return -1;
}
struct lnx_sched_param { int sched_priority; };
EXPORT int glibc_pthread_setschedparam(unsigned long thread, int policy, const struct lnx_sched_param *param)
{
    static int (*shim)(unsigned long, int, const struct lnx_sched_param *);
    struct lnx_sched_param zero = { 0 };

    if (!shim) shim = (int (*)(unsigned long, int, const struct lnx_sched_param *))
                      shim_sym("pthread_setschedparam", "GLIBC_2.2.5");
    if (lnx_policy_hint(policy))
    {
        if (param && param->sched_priority != 0) return 22;   /* Linux: EINVAL */
        policy = 0;
        param = &zero;
    }
    else if (!lnx_policy_known(policy)) return 22;
    return shim ? shim(thread, policy, param) : 38;             /* ENOSYS */
}
EXPORT int glibc_pthread_attr_setschedpolicy(void *attr, int policy)
{
    static int (*shim)(void *, int);

    if (!shim) shim = (int (*)(void *, int))shim_sym("pthread_attr_setschedpolicy", "GLIBC_2.2.5");
    if (lnx_policy_hint(policy)) policy = 0;
    else if (!lnx_policy_known(policy)) return 22;
    return shim ? shim(attr, policy) : 38;
}
GLIBC_VER(glibc_sched_get_priority_max, "sched_get_priority_max@GLIBC_2.2.5");
GLIBC_VER(glibc_sched_get_priority_min, "sched_get_priority_min@GLIBC_2.2.5");
GLIBC_VER(glibc_pthread_setschedparam, "pthread_setschedparam@GLIBC_2.2.5");
GLIBC_VER(glibc_pthread_attr_setschedpolicy, "pthread_attr_setschedpolicy@GLIBC_2.2.5");

/*
 * libc6-shim functions that assert on Linux values they do not know
 * (pre-check of the module's imports against the shim source, 2026-12-22,
 * PLAN 58; shkhln/libc6-shim master): fix up the arguments, then call the
 * shim's own function so its translation (sockaddr, addrinfo, paths) is
 * kept.  getauxval is answered here completely.
 */
#include <sys/auxv.h>
#include <sys/socket.h>
#include <stdarg.h>
#include <cpuid.h>

/* getauxval (glibc 2.16): the shim answers only AT_SYSINFO_EHDR and
 * asserts on every other type, so any CPU-feature or page-size query
 * kills the module.  Linux x86-64 numbers; values from FreeBSD. */
EXPORT unsigned long glibc_getauxval(unsigned long type)
{
    static unsigned char rnd[16];
    static int have_rnd;
    unsigned int a, b, c, d;
    unsigned long v = 0;

    switch (type)
    {
    case 3: case 4: case 5: case 7: case 9:        /* PHDR PHENT PHNUM BASE ENTRY: same numbers */
        if (elf_aux_info((int)type, &v, sizeof(v)) == 0) return v;
        break;
    case 6:  return (unsigned long)getpagesize();  /* AT_PAGESZ */
    case 11: return getuid();                      /* AT_UID */
    case 12: return geteuid();
    case 13: return getgid();
    case 14: return getegid();
    case 15: return (unsigned long)"x86_64";       /* AT_PLATFORM */
    case 16:                                       /* AT_HWCAP: CPUID(1).EDX, as Linux on x86 */
        if (__get_cpuid(1, &a, &b, &c, &d)) return d;
        break;
    case 17: return 100;                           /* AT_CLKTCK: Linux USER_HZ */
    case 23: return issetugid();                   /* AT_SECURE */
    case 25:                                       /* AT_RANDOM: 16 random bytes */
        if (!have_rnd) { arc4random_buf(rnd, sizeof(rnd)); have_rnd = 1; }
        return (unsigned long)rnd;
    case 26: return 0;                             /* AT_HWCAP2: no extra x86 bits claimed */
    case 33: return 0;                             /* AT_SYSINFO_EHDR: no vDSO (as the shim) */
    case 51: return 2048;                          /* AT_MINSIGSTKSZ */
    }
    errno = 2;                                     /* ENOENT, as glibc for unknown types */
    return 0;
}
GLIBC_VER(glibc_getauxval, "getauxval@GLIBC_2.16");

/* open: the shim knows O_RDONLY..O_NONBLOCK, DIRECTORY, CLOEXEC, TMPFILE
 * and asserts on the rest (O_NOFOLLOW, O_NOATIME, O_PATH, O_SYNC, O_DSYNC,
 * O_DIRECT, O_ASYNC).  Those opens are done here; all others go to it. */
#define SHIM_OPEN_FLAGS 0x490fc3
EXPORT int glibc_open(const char *path, int flags, ...)
{
    static int (*shim)(const char *, int, ...);
    char pb[1024];
    int mode = 0, fd;
    long r;
    va_list ap;

    if (flags & 0x40 || (flags & 0x410000) == 0x410000)   /* O_CREAT / O_TMPFILE take a mode */
    {
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    /* Faked Linux files first (/proc/modules, /proc/<pid>/status, DMI...),
     * for every flag set: before, plain-flag opens went to the shim and
     * only raw syscalls / unusual flags saw the Linux text (PLAN 71). */
    if (proc_fake_open(path, flags, &r)) { if (r < 0) { errno = (int)-r; return -1; } return (int)r; }
    if (!(flags & ~SHIM_OPEN_FLAGS))
    {
        if (!shim) shim = (int (*)(const char *, int, ...))shim_sym("open", "GLIBC_2.2.5");
        if (shim) return shim(path, flags, mode);
    }
    fd = open(lnx_path(path, pb, sizeof(pb)), lnx_oflags(flags), mode);
    if (fd == -1) set_lnx_errno();
    return fd;
}
GLIBC_VER(glibc_open, "open@GLIBC_2.2.5");

/* fopen/fopen64: libc6-shim's call FreeBSD's fopen, which finds no
 * /proc/modules or Linux /proc/<pid>/status.  Faked Linux files are served
 * as a stream over the memfd (the shim's FILE is FreeBSD's, so fdopen's is
 * the same kind); every other path goes to the shim (PLAN 71). */
#include <stdio.h>
static FILE *glibc_fopen_any(const char *name, const char *path, const char *mode)
{
    FILE *(*shim)(const char *, const char *) = (FILE *(*)(const char *, const char *))shim_sym(name, "GLIBC_2.2.5");
    long r;

    if (mode && mode[0] == 'r' && !strchr(mode, '+') && proc_fake_open(path, 0x80000 /* O_CLOEXEC */, &r))
    {
        FILE *f;
        if (r < 0) { errno = (int)-r; return NULL; }
        if (!(f = fdopen((int)r, "r"))) close((int)r);
        return f;
    }
    if (!shim) { errno = ENOSYS; return NULL; }
    {
        char pb[1024];
        return shim(lnx_path(path, pb, sizeof(pb)), mode);   /* /proc -> linprocfs, /etc/mtab -> mounts */
    }
}
EXPORT FILE *glibc_fopen(const char *path, const char *mode) { return glibc_fopen_any("fopen", path, mode); }
EXPORT FILE *glibc_fopen64(const char *path, const char *mode) { return glibc_fopen_any("fopen64", path, mode); }
GLIBC_VER(glibc_fopen, "fopen@GLIBC_2.2.5");
GLIBC_VER(glibc_fopen64, "fopen64@GLIBC_2.2.5");

/* readlink/readlinkat/realpath (PLAN 84): /proc/self/fd/N as Linux answers
 * it (proc_fd_link: libc6-shim refuses it with EACCES, linprocfs gives
 * EINVAL to a native process); every other path goes to the shim. */
EXPORT ssize_t glibc_readlink(const char *path, char *buf, size_t size)
{
    static ssize_t (*shim)(const char *, char *, size_t);
    long r;

    if (proc_fd_link(path, buf, size, &r)) { if (r < 0) { errno = (int)-r; return -1; } return r; }
    if (!shim) shim = (ssize_t (*)(const char *, char *, size_t))shim_sym("readlink", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    return shim(path, buf, size);
}
EXPORT ssize_t glibc_readlinkat(int dirfd, const char *path, char *buf, size_t size)
{
    static ssize_t (*shim)(int, const char *, char *, size_t);
    long r;

    if (proc_fd_link(path, buf, size, &r)) { if (r < 0) { errno = (int)-r; return -1; } return r; }
    if (!shim) shim = (ssize_t (*)(int, const char *, char *, size_t))shim_sym("readlinkat", "GLIBC_2.4");
    if (!shim) { errno = 38; return -1; }
    return shim(dirfd, path, buf, size);
}
static char *glibc_realpath_any(const char *ver, const char *path, char *resolved)
{
    char *(*shim)(const char *, char *) = (char *(*)(const char *, char *))shim_sym("realpath", ver);
    char tmp[PATH_MAX + 32];
    long r;

    if (proc_fd_link(path, tmp, sizeof(tmp) - 1, &r))
    {
        if (r < 0) { errno = (int)-r; return NULL; }
        tmp[r] = 0;
        if (tmp[0] != '/') { errno = 2; return NULL; }       /* socket:[..] etc.: Linux ENOENT */
        path = tmp;                                          /* resolve the target as Linux does */
    }
    if (!shim) { errno = 38; return NULL; }
    return shim(path, resolved);
}
EXPORT char *glibc_realpath(const char *path, char *resolved) { return glibc_realpath_any("GLIBC_2.3", path, resolved); }
EXPORT char *glibc_realpath_225(const char *path, char *resolved) { return glibc_realpath_any("GLIBC_2.2.5", path, resolved); }
GLIBC_VER(glibc_readlink, "readlink@GLIBC_2.2.5");
GLIBC_VER(glibc_readlinkat, "readlinkat@GLIBC_2.4");
GLIBC_VER(glibc_realpath, "realpath@GLIBC_2.3");
GLIBC_VER(glibc_realpath_225, "realpath@GLIBC_2.2.5");

/* glibc syscall() (PLAN 84): the module imports it, and libc6-shim's
 * version knows only a fixed list of Linux numbers.  Our emulator
 * (child_linux_syscall, the same one that serves the module's raw syscall
 * instructions) answers first; numbers it does not emulate go to the shim.
 * glibc contract: result, or -1 with errno (Linux values, as the stand-in's
 * other wrappers).  Each number is logged once, so a run shows what the
 * module asks the kernel this way. */
static unsigned char syscall_seen[512 / 8];
EXPORT long glibc_syscall(long nr, ...)
{
    static long (*shim)(long, ...);
    long a[6], r;
    va_list ap;
    int i;

    va_start(ap, nr);
    for (i = 0; i < 6; i++) a[i] = va_arg(ap, long);
    va_end(ap);
    lnx_quiet = 1;
    lnx_not_emulated = 0;
    r = child_linux_syscall(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    lnx_quiet = 0;
    if (nr >= 0 && nr < 512 && !(syscall_seen[nr / 8] & (1 << (nr % 8))))
    {
        syscall_seen[nr / 8] |= 1 << (nr % 8);
        say("eac-libc: glibc syscall(%ld, %#lx, %#lx, %#lx) = %ld%s (first use)\n", nr, a[0], a[1], a[2], r,
            !lnx_not_emulated ? "" : (nr == 57 || nr == 125 || nr == 234 || nr == 274 || nr == 293)
            ? " -> libc6-shim" : " (not emulated: ENOSYS)");
    }
    /* libc6-shim's syscall() aborts the process on any number outside its
     * list (src/libc/sys/syscall.c: 1 2 9 39 57 125 186 202 228 234 274 293
     * 318 319); of those we do not emulate fork 57, capget 125, tgkill 234,
     * get_robust_list 274, pipe2 293.  Everything else: Linux's answer for
     * an unknown syscall, -1 ENOSYS. */
    if (lnx_not_emulated && nr != 57 && nr != 125 && nr != 234 && nr != 274 && nr != 293)
    {
        errno = 38;
        return -1;
    }
    if (lnx_not_emulated)
    {
        if (!shim) shim = (long (*)(long, ...))shim_sym("syscall", "GLIBC_2.2.5");
        if (!shim) { errno = 38; return -1; }
        return shim(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
    if (r < 0 && r > -4096) { errno = (int)-r; return -1; }
    return r;
}
GLIBC_VER(glibc_syscall, "syscall@GLIBC_2.2.5");

/* getaddrinfo: the shim knows AI flags 0x01-0x20 and families
 * UNSPEC/INET/INET6 only.  AI_NUMERICSERV (0x400) becomes a check here;
 * AI_IDN and friends (0x40-0x200, unicode names) are dropped. */
struct lnx_addrinfo { int ai_flags, ai_family, ai_socktype, ai_protocol; unsigned int ai_addrlen;
                      void *ai_addr; char *ai_canonname; struct lnx_addrinfo *ai_next; };

/* Network log (PLAN 86): which hosts the module resolves and connects to,
 * and how that ends; the Wine log cannot show the module's own sockets.
 * Linux sockaddr: family (u16), then port (be16) + IPv4, or port,
 * flowinfo, IPv6.  Up to 128 lines. */
static int net_logged;
static void net_addr(const void *sa, char *out, size_t size)
{
    const unsigned char *b = sa;
    unsigned short fam = sa ? *(const unsigned short *)sa : 0;
    if (fam == 2)
        snprintf(out, size, "%u.%u.%u.%u:%u", b[4], b[5], b[6], b[7], (b[2] << 8) | b[3]);
    else if (fam == 10)
    {
        int i, n = snprintf(out, size, "[");
        for (i = 0; i < 16 && n < (int)size - 6; i += 2)
            n += snprintf(out + n, size - n, "%s%x", i ? ":" : "", (b[8 + i] << 8) | b[9 + i]);
        snprintf(out + n, size - n, "]:%u", (b[2] << 8) | b[3]);
    }
    else if (fam == 1)
        snprintf(out, size, "unix:%s", b + 2);
    else
        snprintf(out, size, "family %u", fam);
}
static void net_log_err(const char *what, int fd)
{
    int e = errno;
    if (net_logged++ < 128) say("eac-libc net: %s(fd %d) failed, Linux errno %d\n", what, fd, e);
    errno = e;
}
static void net_log_gai(const char *node, const char *service, int r, const struct lnx_addrinfo *res)
{
    char a[128] = "";
    if (net_logged++ >= 128) return;
    if (res && res->ai_addr) net_addr(res->ai_addr, a, sizeof(a));
    say("eac-libc net: getaddrinfo(%s, %s) = %d%s%s\n", node ? node : "NULL", service ? service : "NULL", r,
        *a ? " first " : "", a);
}
EXPORT int glibc_getaddrinfo(const char *node, const char *service, const struct lnx_addrinfo *hints,
                             struct lnx_addrinfo **res)
{
    static int (*shim)(const char *, const char *, const struct lnx_addrinfo *, struct lnx_addrinfo **);
    struct lnx_addrinfo h;

    if (!shim) shim = (int (*)(const char *, const char *, const struct lnx_addrinfo *, struct lnx_addrinfo **))
                      shim_sym("getaddrinfo", "GLIBC_2.2.5");
    if (!shim) return -4;                                   /* EAI_FAIL */
    if (!hints)
    {
        int r = shim(node, service, NULL, res);
        net_log_gai(node, service, r, r == 0 && res ? *res : NULL);
        return r;
    }
    h = *hints;
    if (h.ai_family != 0 && h.ai_family != 2 && h.ai_family != 10) return -6;   /* EAI_FAMILY */
    if ((h.ai_flags & 0x400) && service)                    /* AI_NUMERICSERV */
    {
        const char *q = service;
        if (!*q) return -8;                                 /* EAI_SERVICE */
        for (; *q; q++) if (*q < '0' || *q > '9') return -8;
    }
    h.ai_flags &= 0x3f;
    {
        int r = shim(node, service, &h, res);
        net_log_gai(node, service, r, r == 0 && res ? *res : NULL);
        return r;
    }
}
GLIBC_VER(glibc_getaddrinfo, "getaddrinfo@GLIBC_2.2.5");

/* connect: the shim wants exactly sizeof(sockaddr_in)/sockaddr_in6 for
 * INET/INET6 (callers often pass a sockaddr_storage length, which Linux
 * accepts) and <= sizeof(sockaddr_un) for UNIX. */
EXPORT int glibc_connect(int s, const void *addr, unsigned int len)
{
    static int (*shim)(int, const void *, unsigned int);
    unsigned short fam = addr ? *(const unsigned short *)addr : 0;

    if (!shim) shim = (int (*)(int, const void *, unsigned int))shim_sym("connect", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    if (fam == 2) { if (len < 16) { errno = 22; return -1; } len = 16; }
    else if (fam == 10) { if (len < 28) { errno = 22; return -1; } len = 28; }
    else if (fam == 1 && len > 110) len = 110;
    else if (fam != 1 && fam != 2 && fam != 10) { errno = 97; return -1; }   /* EAFNOSUPPORT */
    {
        int r = shim(s, addr, len), e;
        if (r == -1) shim_errno_fix();
        e = errno;
        if (net_logged++ < 128)
        {
            char a[128];
            net_addr(addr, a, sizeof(a));
            say("eac-libc net: connect(fd %d, %s) = %d%s%s\n", s, a, r, r ? " errno " : "",
                r ? (e == 115 ? "115 EINPROGRESS" : e == 111 ? "111 ECONNREFUSED" : e == 110 ? "110 ETIMEDOUT" : "other") : "");
            if (r && e != 115 && e != 111 && e != 110) say("eac-libc net:   (Linux errno %d)\n", e);
        }
        errno = e;
        return r;
    }
}
GLIBC_VER(glibc_connect, "connect@GLIBC_2.2.5");

/* bind/listen/accept/shutdown/getsockname/getpeername/socketpair: pass to
 * the libc6-shim with Linux errno translation on failure.  connect() clamps
 * sockaddr lengths (callers pass sockaddr_storage); do the same here. */
static unsigned int lnx_sockaddr_len(const void *addr, unsigned int len)
{
    unsigned short fam = addr ? *(const unsigned short *)addr : 0;
    if (fam == 2) return len < 16 ? (errno = 22, 0u) : 16u;
    if (fam == 10) return len < 28 ? (errno = 22, 0u) : 28u;
    if (fam == 1) return len > 110 ? 110u : len;
    return len;
}
EXPORT int glibc_bind(int s, const void *addr, unsigned int len)
{
    static int (*shim)(int, const void *, unsigned int);
    unsigned int l;
    if (!shim) shim = (int (*)(int, const void *, unsigned int))shim_sym("bind", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    if ((l = lnx_sockaddr_len(addr, len)) == 0 && errno == 22) return -1;
    { int r = shim(s, addr, l); if (r == -1) shim_errno_fix(); return r; }
}
EXPORT int glibc_listen(int s, int backlog)
{
    static int (*shim)(int, int);
    if (!shim) shim = (int (*)(int, int))shim_sym("listen", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    { int r = shim(s, backlog); if (r == -1) shim_errno_fix(); return r; }
}
EXPORT int glibc_accept(int s, void *addr, unsigned int *len)
{
    static int (*shim)(int, void *, unsigned int *);
    if (!shim) shim = (int (*)(int, void *, unsigned int *))shim_sym("accept", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    { int r = shim(s, addr, len); if (r == -1) shim_errno_fix(); return r; }
}
EXPORT int glibc_accept4(int s, void *addr, unsigned int *len, int flags)
{
    static int (*shim)(int, void *, unsigned int *, int);
    /* Linux: SOCK_CLOEXEC=02000000, SOCK_NONBLOCK=00004000 */
    if (!shim) shim = (int (*)(int, void *, unsigned int *, int))shim_sym("accept4", "GLIBC_2.10");
    if (!shim)
    {
        int fd = glibc_accept(s, addr, len);
        if (fd == -1) return -1;
        if (flags & 00004000) { int fl = fcntl(fd, F_GETFL); if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK); }
        if (flags & 02000000) { int fl = fcntl(fd, F_GETFD); if (fl >= 0) fcntl(fd, F_SETFD, fl | FD_CLOEXEC); }
        return fd;
    }
    { int r = shim(s, addr, len, flags); if (r == -1) shim_errno_fix(); return r; }
}
EXPORT int glibc_shutdown(int s, int how)
{
    static int (*shim)(int, int);
    if (!shim) shim = (int (*)(int, int))shim_sym("shutdown", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    { int r = shim(s, how); if (r == -1) shim_errno_fix(); return r; }
}
EXPORT int glibc_getsockname(int s, void *addr, unsigned int *len)
{
    static int (*shim)(int, void *, unsigned int *);
    if (!shim) shim = (int (*)(int, void *, unsigned int *))shim_sym("getsockname", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    { int r = shim(s, addr, len); if (r == -1) shim_errno_fix(); return r; }
}
EXPORT int glibc_getpeername(int s, void *addr, unsigned int *len)
{
    static int (*shim)(int, void *, unsigned int *);
    if (!shim) shim = (int (*)(int, void *, unsigned int *))shim_sym("getpeername", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    { int r = shim(s, addr, len); if (r == -1) shim_errno_fix(); return r; }
}
EXPORT int glibc_socketpair(int d, int t, int p, int sv[2])
{
    static int (*shim)(int, int, int, int *);
    if (!shim) shim = (int (*)(int, int, int, int *))shim_sym("socketpair", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    { int r = shim(d, t, p, sv); if (r == -1) shim_errno_fix(); return r; }
}
GLIBC_VER(glibc_bind, "bind@GLIBC_2.2.5");
GLIBC_VER(glibc_listen, "listen@GLIBC_2.2.5");
GLIBC_VER(glibc_accept, "accept@GLIBC_2.2.5");
GLIBC_VER(glibc_shutdown, "shutdown@GLIBC_2.2.5");
GLIBC_VER(glibc_getsockname, "getsockname@GLIBC_2.2.5");
GLIBC_VER(glibc_getpeername, "getpeername@GLIBC_2.2.5");
GLIBC_VER(glibc_socketpair, "socketpair@GLIBC_2.2.5");

/* send/recv: hint flags the shim does not know are dropped: MSG_CONFIRM
 * 0x800, MSG_MORE 0x8000, MSG_ZEROCOPY 0x4000000, MSG_FASTOPEN 0x20000000. */
#define LNX_MSG_HINTS (0x800 | 0x8000 | 0x4000000 | 0x20000000)
EXPORT long glibc_send(int s, const void *buf, size_t len, int flags)
{
    static long (*shim)(int, const void *, size_t, int);
    if (!shim) shim = (long (*)(int, const void *, size_t, int))shim_sym("send", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    {
        long r = shim(s, buf, len, flags & ~LNX_MSG_HINTS);
        if (r == -1) { shim_errno_fix(); net_log_err("send", s); }
        return r;
    }
}
EXPORT long glibc_recv(int s, void *buf, size_t len, int flags)
{
    static long (*shim)(int, void *, size_t, int);
    if (!shim) shim = (long (*)(int, void *, size_t, int))shim_sym("recv", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    {
        long r = shim(s, buf, len, flags & ~LNX_MSG_HINTS);
        if (r == -1) { shim_errno_fix(); net_log_err("recv", s); }
        return r;
    }
}
EXPORT long glibc_sendto(int s, const void *buf, size_t len, int flags, const void *addr, unsigned int alen)
{
    static long (*shim)(int, const void *, size_t, int, const void *, unsigned int);
    if (!shim) shim = (long (*)(int, const void *, size_t, int, const void *, unsigned int))shim_sym("sendto", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    { long r = shim(s, buf, len, flags & ~LNX_MSG_HINTS, addr, alen); if (r == -1) { shim_errno_fix(); net_log_err("sendto", s); } return r; }
}
EXPORT long glibc_recvfrom(int s, void *buf, size_t len, int flags, void *addr, unsigned int *alen)
{
    static long (*shim)(int, void *, size_t, int, void *, unsigned int *);
    if (!shim) shim = (long (*)(int, void *, size_t, int, void *, unsigned int *))shim_sym("recvfrom", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    { long r = shim(s, buf, len, flags & ~LNX_MSG_HINTS, addr, alen); if (r == -1) { shim_errno_fix(); net_log_err("recvfrom", s); } return r; }
}
EXPORT long glibc_sendmsg(int s, const void *msg, int flags)
{
    static long (*shim)(int, const void *, int);
    if (!shim) shim = (long (*)(int, const void *, int))shim_sym("sendmsg", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    { long r = shim(s, msg, flags & ~LNX_MSG_HINTS); if (r == -1) { shim_errno_fix(); net_log_err("sendmsg", s); } return r; }
}
EXPORT long glibc_recvmsg(int s, void *msg, int flags)
{
    static long (*shim)(int, void *, int);
    if (!shim) shim = (long (*)(int, void *, int))shim_sym("recvmsg", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    { long r = shim(s, msg, flags & ~LNX_MSG_HINTS); if (r == -1) { shim_errno_fix(); net_log_err("recvmsg", s); } return r; }
}
GLIBC_VER(glibc_send, "send@GLIBC_2.2.5");
GLIBC_VER(glibc_recv, "recv@GLIBC_2.2.5");
GLIBC_VER(glibc_sendto, "sendto@GLIBC_2.2.5");
GLIBC_VER(glibc_recvfrom, "recvfrom@GLIBC_2.2.5");
GLIBC_VER(glibc_sendmsg, "sendmsg@GLIBC_2.2.5");
GLIBC_VER(glibc_recvmsg, "recvmsg@GLIBC_2.2.5");
GLIBC_VER(glibc_accept4, "accept4@GLIBC_2.10");

/* read/write/writev/socket/poll/epoll_wait: the shim's own functions, with
 * errno translated on failure (shim_errno_fix; ECONNRESET on a socket read
 * was FreeBSD 54 = Linux EBADE) */
#define SHIM_PASS(ret_t, name, ver, params, args)                              \
EXPORT ret_t glibc_##name params                                              \
{                                                                             \
    static ret_t (*shim) params;                                              \
    ret_t r;                                                                  \
    if (!shim) shim = (ret_t (*) params)shim_sym(#name, ver);                \
    if (!shim) { errno = 38; return -1; }                                     \
    r = shim args;                                                            \
    if (r == -1) shim_errno_fix();                                            \
    return r;                                                                 \
}
SHIM_PASS(long, read, "GLIBC_2.2.5", (int fd, void *b, size_t n), (fd, b, n))
SHIM_PASS(long, write, "GLIBC_2.2.5", (int fd, const void *b, size_t n), (fd, b, n))
SHIM_PASS(long, writev, "GLIBC_2.2.5", (int fd, const void *v, int n), (fd, v, n))
SHIM_PASS(int, socket, "GLIBC_2.2.5", (int d, int t, int p), (d, t, p))
SHIM_PASS(int, poll, "GLIBC_2.2.5", (void *f, unsigned long n, int t), (f, n, t))
EXPORT int glibc_select(int nfds, void *rd, void *wr, void *ex, void *tv)
{
    static int (*shim)(int, void *, void *, void *, void *);
    int r;
    if (!shim) shim = (int (*)(int, void *, void *, void *, void *))shim_sym("select", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    r = shim(nfds, rd, wr, ex, tv);
    if (r == -1) shim_errno_fix();
    return r;
}
SHIM_PASS(int, epoll_wait, "GLIBC_2.3.2", (int e, void *ev, int m, int t), (e, ev, m, t))
EXPORT void glibc_freeaddrinfo(struct lnx_addrinfo *res)
{
    static void (*shim)(struct lnx_addrinfo *);
    if (!shim) shim = (void (*)(struct lnx_addrinfo *))shim_sym("freeaddrinfo", "GLIBC_2.2.5");
    if (shim) shim(res);
}
EXPORT int glibc_getnameinfo(const void *sa, unsigned int slen, char *host, unsigned int hlen, char *serv, unsigned int slen2, int flags)
{
    static int (*shim)(const void *, unsigned int, char *, unsigned int, char *, unsigned int, int);
    if (!shim) shim = (int (*)(const void *, unsigned int, char *, unsigned int, char *, unsigned int, int))shim_sym("getnameinfo", "GLIBC_2.2.5");
    if (!shim) return -4; /* EAI_FAIL */
    return shim(sa, slen, host, hlen, serv, slen2, flags);
}
GLIBC_VER(glibc_read, "read@GLIBC_2.2.5");
GLIBC_VER(glibc_write, "write@GLIBC_2.2.5");
GLIBC_VER(glibc_writev, "writev@GLIBC_2.2.5");
GLIBC_VER(glibc_socket, "socket@GLIBC_2.2.5");
GLIBC_VER(glibc_poll, "poll@GLIBC_2.2.5");
GLIBC_VER(glibc_select, "select@GLIBC_2.2.5");
GLIBC_VER(glibc_epoll_wait, "epoll_wait@GLIBC_2.3.2");
GLIBC_VER(glibc_freeaddrinfo, "freeaddrinfo@GLIBC_2.2.5");
GLIBC_VER(glibc_getnameinfo, "getnameinfo@GLIBC_2.2.5");

/*
 * More glibc functions the module imports that went straight to
 * libc6-shim (PLAN 137, found with eac-imports-check.sh VERBOSE=1 and the
 * shim source; test tests/eac_libc_gaps.c):
 *  - close/ftruncate/lseek64/epoll_create/epoll_ctl, opendir/fdopen/popen:
 *    real shim functions, but errno came back as the FreeBSD number (the
 *    installed shim translates 4 values).  Same SHIM_PASS as read/write.
 *  - uname: the shim answered sysname "FreeBSD", release "15.1-RELEASE",
 *    while the module's raw uname syscall (63) answers Linux.  Now the same
 *    Linux answer on both paths (lnx_uname).
 *  - signal: the shim asserted (abort) on every Linux signal whose number
 *    differs on FreeBSD (SIGUSR1 10, SIGCHLD 17, real-time 34+, ...) and
 *    passed SIGSTKFLT 16 on as FreeBSD's SIGURG.
 *  - ioctl: the shim aborted on any request it does not list.
 */
SHIM_PASS(int, close, "GLIBC_2.2.5", (int fd), (fd))
SHIM_PASS(int, ftruncate, "GLIBC_2.2.5", (int fd, off_t len), (fd, len))
SHIM_PASS(off_t, lseek64, "GLIBC_2.2.5", (int fd, off_t off, int whence), (fd, off, whence))
SHIM_PASS(int, epoll_create, "GLIBC_2.3.2", (int size), (size))
SHIM_PASS(int, epoll_ctl, "GLIBC_2.3.2", (int e, int op, int fd, void *ev), (e, op, fd, ev))

/* As SHIM_PASS, for functions that fail with NULL */
#define SHIM_PASS_PTR(name, ver, params, args)                                 \
EXPORT void *glibc_##name params                                              \
{                                                                             \
    static void *(*shim) params;                                              \
    void *r;                                                                  \
    if (!shim) shim = (void *(*) params)shim_sym(#name, ver);                \
    if (!shim) { errno = 38; return NULL; }                                   \
    r = shim args;                                                            \
    if (!r) shim_errno_fix();                                                 \
    return r;                                                                 \
}
SHIM_PASS_PTR(opendir, "GLIBC_2.2.5", (const char *path), (path))
SHIM_PASS_PTR(fdopen, "GLIBC_2.2.5", (int fd, const char *mode), (fd, mode))
SHIM_PASS_PTR(popen, "GLIBC_2.2.5", (const char *cmd, const char *mode), (cmd, mode))

/* uname: Linux struct new_utsname, the same answer as syscall 63 */
EXPORT int glibc_uname(char *u)
{
    lnx_uname(u);
    return 0;
}

/* Linux signal number -> FreeBSD; -1 when FreeBSD has none (SIGSTKFLT 16,
 * SIGPWR 30, glibc's reserved 32/33) or it is out of range. */
static int lnx_to_bsd_sig(int l)
{
    static const signed char low[32] = {
        0, 1, 2, 3, 4, 5, 6, SIGBUS, 8, 9, SIGUSR1, 11, SIGUSR2, 13, 14, 15,
        -1, SIGCHLD, SIGCONT, SIGSTOP, SIGTSTP, 21, 22, SIGURG, 24, 25, 26, 27, 28, SIGIO, -1, SIGSYS };
    if (l >= 1 && l < 32) return low[l];
    if (l >= 34 && l <= 64 && SIGRTMIN + (l - 34) <= SIGRTMAX) return SIGRTMIN + (l - 34);
    return -1;
}
/* FreeBSD signal number -> Linux (the inverse of lnx_to_bsd_sig) */
static int bsd_to_lnx_sig(int b)
{
    int l;
    for (l = 1; l <= 64; l++)
        if (lnx_to_bsd_sig(l) == b) return l;
    return b;
}

/* The module's handlers, per FreeBSD signal.  sig_tramp calls them with
 * the Linux number, as a glibc handler expects.  sig_native keeps the
 * handler that was there before (Wine's, with SA_SIGINFO and its flags):
 * when the module puts back what signal() returned to it, that sigaction
 * is restored exactly instead of being called through the trampoline. */
static void (*sig_lnx[SIGRTMAX + 1])(int);
static struct sigaction sig_native[SIGRTMAX + 1];
static void sig_tramp(int b)
{
    void (*h)(int) = sig_lnx[b];
    if (h && h != SIG_DFL && h != SIG_IGN) h(bsd_to_lnx_sig(b));
}

EXPORT void (*glibc_signal(int lsig, void (*h)(int)))(int)
{
    struct sigaction sa, old;
    void (*prev_lnx)(int);
    int b = lnx_to_bsd_sig(lsig);

    if (b <= 0 || b == SIGKILL || b == SIGSTOP) { errno = 22; return SIG_ERR; }  /* EINVAL, as glibc */
    prev_lnx = sig_lnx[b] ? sig_lnx[b] : SIG_DFL;
    if (b == SIGSYS)
    {
        /* SIGSYS carries the module's own Linux syscalls (winesud, child
         * mode) and Wine's: replacing it would stop every emulated
         * syscall.  Record the request, keep the handler. */
        say("eac-libc: module signal(SIGSYS, %p) kept out (syscall handler stays)\n", (void *)h);
        sig_lnx[b] = h;
        return prev_lnx;
    }
    if (sigaction(b, NULL, &old) == -1) { set_lnx_errno(); return SIG_ERR; }
    memset(&sa, 0, sizeof(sa));
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;                       /* glibc signal(): BSD semantics */
    if (h == SIG_DFL || h == SIG_IGN)
        sa.sa_handler = h;
    else if (sig_native[b].sa_handler && h == sig_native[b].sa_handler)
        sa = sig_native[b];                         /* the module restores Wine's handler */
    else
    {
        sig_lnx[b] = h;
        sa.sa_handler = sig_tramp;
    }
    if (sigaction(b, &sa, NULL) == -1) { sig_lnx[b] = prev_lnx; set_lnx_errno(); return SIG_ERR; }
    if (old.sa_handler == sig_tramp) return prev_lnx;
    if (old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN) sig_native[b] = old;
    return old.sa_handler;                          /* union: sa_sigaction for SA_SIGINFO */
}

/* ioctl: requests libc6-shim translates go to it (NVIDIA, nvidia-modeset,
 * OSS, DRM, TIOCGWINSZ, FIONREAD, FIONBIO, SIOCGIFCONF, SNDCTL_SYSINFO,
 * NV_UVM_*: its list in src/libc/sys/ioctl.c).  Any other request was an
 * abort; now -1 ENOTTY, what the module's raw ioctl syscall (16) answers.
 * Each unknown request is logged, to see what the module asks for. */
static int shim_ioctl_known(unsigned long req)
{
    unsigned int cmd = req & 0xffff;
    return (cmd >= 0x4600 && cmd <= 0x46ff) || cmd == 0x6d00 ||
           (cmd >= 0x4d00 && cmd <= 0x510e) || (cmd >= 0x6400 && cmd <= 0x64ff) ||
           req == 0x5413 || req == 0x541b || req == 0x5421 || req == 0x8912 ||
           req == 0x84f85801 || req == 0x30000001 || req == 0x30000002;
}
EXPORT int glibc_ioctl(int fd, unsigned long req, ...)
{
    static int (*shim)(int, unsigned long, ...);
    va_list ap;
    void *arg;
    int r;

    va_start(ap, req);
    arg = va_arg(ap, void *);
    va_end(ap);
    if (!shim_ioctl_known(req))
    {
        say("eac-libc: module ioctl(%d, %#lx) not translated: ENOTTY\n", fd, req);
        errno = 25;
        return -1;
    }
    if (!shim) shim = (int (*)(int, unsigned long, ...))shim_sym("ioctl", "GLIBC_2.2.5");
    if (!shim) { errno = 38; return -1; }
    r = shim(fd, req, arg);
    if (r == -1) shim_errno_fix();
    return r;
}
GLIBC_VER(glibc_close, "close@GLIBC_2.2.5");
GLIBC_VER(glibc_ftruncate, "ftruncate@GLIBC_2.2.5");
GLIBC_VER(glibc_lseek64, "lseek64@GLIBC_2.2.5");
GLIBC_VER(glibc_epoll_create, "epoll_create@GLIBC_2.3.2");
GLIBC_VER(glibc_epoll_ctl, "epoll_ctl@GLIBC_2.3.2");
GLIBC_VER(glibc_opendir, "opendir@GLIBC_2.2.5");
GLIBC_VER(glibc_fdopen, "fdopen@GLIBC_2.2.5");
GLIBC_VER(glibc_popen, "popen@GLIBC_2.2.5");
GLIBC_VER(glibc_uname, "uname@GLIBC_2.2.5");
GLIBC_VER(glibc_signal, "signal@GLIBC_2.2.5");
GLIBC_VER(glibc_ioctl, "ioctl@GLIBC_2.2.5");

/* pthread_create in child mode: winesud keeps its settings per thread and
 * copies them only on fork(), so threads the EAC module starts ran its raw
 * Linux syscalls straight into the FreeBSD kernel (_23 run: a module thread
 * stopped right after `syscall` with rax 22, the game process stalled and
 * EAC's bootstrapper waited for /tmp/eac_wine_pid_<pid> forever; PLAN 59).
 * Each new thread first turns Linux syscall handling on for itself, with
 * the same allowed ranges, then runs the module's start routine.  Outside
 * child mode (Wine running: ntdll owns this) it changes nothing. */
struct child_start { void *(*fn)(void *); void *arg; };
static void *child_thread_start(void *p)
{
    struct child_start c = *(struct child_start *)p;
    struct winesud_args mine;

    free(p);
    while (__atomic_test_and_set(&sud_lock, __ATOMIC_ACQUIRE)) ;
    mine = sud;
    __atomic_clear(&sud_lock, __ATOMIC_RELEASE);
    if (ioctl(sud_fd, WINESUD_IOC_ON, &mine) == -1)
        say("eac-libc child: WINESUD_IOC_ON on a module thread failed (%d)\n", errno);
    return c.fn(c.arg);
}
static int child_pthread_create(const char *ver, unsigned long *th, const void *attr, void *(*fn)(void *), void *arg)
{
    int (*shim)(unsigned long *, const void *, void *(*)(void *), void *) =
        (int (*)(unsigned long *, const void *, void *(*)(void *), void *))shim_sym("pthread_create", ver);
    struct child_start *c;

    if (!shim) return 11;                                   /* EAGAIN */
    if (!child_on || sud_fd < 0 || !(c = malloc(sizeof(*c)))) return shim(th, attr, fn, arg);
    c->fn = fn;
    c->arg = arg;
    return shim(th, attr, child_thread_start, c);
}
EXPORT int glibc_pthread_create_225(unsigned long *th, const void *attr, void *(*fn)(void *), void *arg)
{ return child_pthread_create("GLIBC_2.2.5", th, attr, fn, arg); }
EXPORT int glibc_pthread_create_234(unsigned long *th, const void *attr, void *(*fn)(void *), void *arg)
{ return child_pthread_create("GLIBC_2.34", th, attr, fn, arg); }
GLIBC_VER(glibc_pthread_create_225, "pthread_create@GLIBC_2.2.5");
GLIBC_VER(glibc_pthread_create_234, "pthread_create@GLIBC_2.34");

/*
 * rtld's bind lock and EAC's load hook (PLAN 61).  EAC's module hooks
 * rtld's r_debug_state() (glibc: _dl_debug_state) to watch library loads.
 * FreeBSD's rtld calls it from dlopen/dlclose with rtld_bind_lock held for
 * writing, and that lock is not recursive (glibc's is): the hook's
 * dl_iterate_phdr then waited for its own thread forever, Wine's first
 * dlopen in the game process never returned and EAC's bootstrapper gave
 * up waiting for the game (_25 run: main thread in dl_iterate_phdr, rtld's
 * r_debug_state patched with a jmp into the module's page).
 *
 * The module's dl_iterate_phdr and dladdr therefore check whether this
 * thread is inside rtld's call of r_debug_state (its return address, a
 * call site found once in rtld's code, is on our stack: the hook jumps,
 * it does not call) and then use rtld's _dl_iterate_phdr_locked, which
 * takes no lock.  Everything is resolved before Wine runs (child mode,
 * right after the module loaded); the module's TLS block for this thread
 * is allocated then too, so a first TLS access in the hook needs no lock.
 */
#include <pthread.h>
#include <pthread_np.h>

typedef int (*phdr_cb)(struct dl_phdr_info *, size_t, void *);
static uintptr_t rdbg_ret[8];                  /* return addresses of `call r_debug_state` */
static int n_rdbg_ret;
static int (*iterate_locked)(phdr_cb, void *);

struct rtld_scan { uintptr_t target, lo, hi; };
static int rtld_text_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    struct rtld_scan *sc = data;
    int i;
    (void)size;
    for (i = 0; i < info->dlpi_phnum; i++)
    {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        uintptr_t lo = info->dlpi_addr + ph->p_vaddr, hi = lo + ph->p_memsz;
        if (ph->p_type == PT_LOAD && (ph->p_flags & PF_X) && sc->target >= lo && sc->target < hi)
        {
            sc->lo = lo;
            sc->hi = hi;
            return 1;
        }
    }
    return 0;
}

static int tls_modid_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    struct tls_find2 { uintptr_t base; size_t modid; } *tf = data;
    (void)size;
    if (info->dlpi_addr != tf->base) return 0;
    tf->modid = info->dlpi_tls_modid;
    return 1;
}

static void rtld_lock_prepare(void *module_base)
{
    struct rtld_scan sc = { 0, 0, 0 };
    struct dl_phdr_info dummy;
    const unsigned char *p;

    (void)dummy;
    iterate_locked = (int (*)(phdr_cb, void *))dlvsym(RTLD_DEFAULT, "_dl_iterate_phdr_locked", "FBSDprivate_1.0");
    sc.target = (uintptr_t)dlvsym(RTLD_DEFAULT, "r_debug_state", "FBSD_1.0");
    if (sc.target && dl_iterate_phdr(rtld_text_cb, &sc) && sc.hi > sc.lo + 5)
    {
        /* every `call rel32` (e8) in rtld's code whose target is r_debug_state */
        for (p = (const unsigned char *)sc.lo; p + 5 <= (const unsigned char *)sc.hi && n_rdbg_ret < 8; p++)
        {
            int32_t rel;
            if (*p != 0xe8) continue;
            memcpy(&rel, p + 1, 4);
            if ((uintptr_t)(p + 5) + (intptr_t)rel == sc.target) rdbg_ret[n_rdbg_ret++] = (uintptr_t)(p + 5);
        }
    }
    say("eac-libc child: rtld r_debug_state %#lx, %d call sites, locked iterator %s\n",
        (unsigned long)sc.target, n_rdbg_ret, iterate_locked ? "found" : "missing");
    /* the module's TLS block for this (Wine's main) thread, allocated now */
    {
        struct tls_find { uintptr_t base; size_t modid; } tf = { (uintptr_t)module_base, 0 };
        extern void *__tls_get_addr(void *);
        struct { unsigned long ti_module, ti_offset; } ti;
        dl_iterate_phdr(tls_modid_cb, &tf);
        if (tf.modid)
        {
            ti.ti_module = tf.modid;
            ti.ti_offset = 0;
            (void)__tls_get_addr(&ti);
        }
    }
}

/* Inside rtld's call of r_debug_state on this thread? */
static int in_rtld_locked(void)
{
    pthread_attr_t a;
    void *stk = NULL;
    size_t ssz = 0;
    uintptr_t *sp, *top;
    int k;

    if (!n_rdbg_ret) return 0;
    if (pthread_attr_init(&a)) return 0;
    if (pthread_attr_get_np(pthread_self(), &a) == 0) pthread_attr_getstack(&a, &stk, &ssz);
    pthread_attr_destroy(&a);
    sp = (uintptr_t *)__builtin_frame_address(0);
    /* The pthread stack bounds hold only when we run on that stack.  Wine
     * calls into unix code on its own syscall stack (1 MB at 0x100000000),
     * so the bound came from the wrong stack and the scan ran past the end of
     * the mapping: SIGSEGV at 0x100100000 in steamclient_init, NIGHTREIGN
     * "Access violation in steamclient_init" (2026-12-28).  Use the pthread
     * bound only when sp is inside it, and stop at the first unmapped page. */
    if (stk && (char *)sp >= (char *)stk && (char *)sp < (char *)stk + ssz)
        top = (uintptr_t *)((char *)stk + ssz);
    else
        top = sp + 16384;                               /* 128 KB if unknown */
    if (top > sp + 131072) top = sp + 131072;           /* at most 1 MB up */
    for (; sp < top; sp++)
    {
        if (((uintptr_t)sp & (PAGE_SIZE - 1)) == 0)     /* entering a new page */
        {
            char present;
            if (mincore(sp, 1, &present) != 0) break;   /* unmapped: stack ends */
        }
        for (k = 0; k < n_rdbg_ret; k++)
            if (*sp == rdbg_ret[k]) return 1;
    }
    return 0;
}

/* Calls the Linux callback with dlpi_name filled for memfd objects. */
struct named_iter { phdr_cb cb; void *data; };
static int named_iter_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    struct named_iter *ni = data;
    if (!info->dlpi_name)
    {
        struct dl_phdr_info copy = *info;
        const char *nm = name_for_base(info->dlpi_addr);
        copy.dlpi_name = nm ? nm : "";
        return ni->cb(&copy, size < sizeof(copy) ? size : sizeof(copy), ni->data);
    }
    return ni->cb(info, size, ni->data);
}
EXPORT int glibc_dl_iterate_phdr(phdr_cb cb, void *data)
{
    struct named_iter ni = { cb, data };
    /* struct dl_phdr_info: same layout as glibc's */
    if (iterate_locked && in_rtld_locked()) return iterate_locked(named_iter_cb, &ni);
    return dl_iterate_phdr(named_iter_cb, &ni);
}
GLIBC_VER(glibc_dl_iterate_phdr, "dl_iterate_phdr@GLIBC_2.2.5");

/* dladdr inside the hook: object name and base from the locked list (no
 * symbol: dli_sname NULL, as glibc for an address with no symbol). */
struct addr_find { uintptr_t a; Dl_info *info; int found; };
static int addr_find_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    struct addr_find *f = data;
    int i;
    (void)size;
    for (i = 0; i < info->dlpi_phnum; i++)
    {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        uintptr_t lo = info->dlpi_addr + ph->p_vaddr;
        if (ph->p_type == PT_LOAD && f->a >= lo && f->a < lo + ph->p_memsz)
        {
            f->info->dli_fname = info->dlpi_name;
            f->info->dli_fbase = (void *)info->dlpi_addr;
            f->info->dli_sname = NULL;
            f->info->dli_saddr = NULL;
            f->found = 1;
            return 1;
        }
    }
    return 0;
}
static int glibc_dladdr_any(const void *addr, Dl_info *info)
{
    int r;
    if (iterate_locked && in_rtld_locked())
    {
        struct addr_find f = { (uintptr_t)addr, info, 0 };
        iterate_locked(addr_find_cb, &f);
        r = f.found;
    }
    else r = dladdr(addr, info);
    if (r && !info->dli_fname)           /* memfd object: glibc gives its dlopen path */
    {
        const char *nm = name_for_base((uintptr_t)info->dli_fbase);
        info->dli_fname = nm ? nm : "";
    }
    return r;
}
EXPORT int glibc_dladdr_225(const void *addr, Dl_info *info) { return glibc_dladdr_any(addr, info); }
EXPORT int glibc_dladdr_234(const void *addr, Dl_info *info) { return glibc_dladdr_any(addr, info); }
GLIBC_VER(glibc_dladdr_225, "dladdr@GLIBC_2.2.5");
GLIBC_VER(glibc_dladdr_234, "dladdr@GLIBC_2.34");
