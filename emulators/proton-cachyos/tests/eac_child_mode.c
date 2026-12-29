/* Test (PLAN 53): child mode of the glibc stand-in.  In EAC's re-exec'd
 * game child, EAC calls our dlopen through ptrace before Wine ran, and the
 * module's raw Linux syscalls must be performed as Linux ones (not reach
 * the FreeBSD kernel, which killed the child with SIGSYS, EAC 210 (#2)).
 *  - a module loaded from a memfd (like EAC's) makes raw Linux getpid (39),
 *    write (1), clock_gettime (228) and gettid (186) in its constructor:
 *    each must return the Linux result;
 *  - it opens /proc/self/comm and /proc/self/status (EAC's "debugger
 *    detected" check, 2026-12-22): both must open, status with TracerPid;
 *  - it reads /sys/devices/virtual/dmi/id/product_name (= kenv
 *    smbios.system.product), and memfd_create@GLIBC_2.27 works (PLAN 55);
 *  - libc6-shim's aborting stubs are replaced: mmap with Linux-only
 *    flags, glibc 2.33 fstat64/stat, dgettext (PLAN 56);
 *  - SCHED_IDLE/BATCH work (the shim asserted on them, PLAN 57);
 *  - under c6-shim-env: getauxval, open O_NOFOLLOW, getaddrinfo
 *    AI_NUMERICSERV, connect with a long length, send MSG_MORE return
 *    instead of hitting the shim's asserts (PLAN 58);
 *  - a thread started through the stand-in's pthread_create runs raw
 *    Linux syscalls as Linux ones (winesud is per thread, PLAN 59);
 *  - dlopen while an EAC-style hook on rtld's r_debug_state calls the
 *    stand-in's dl_iterate_phdr and dladdr: returns (no deadlock on
 *    rtld's bind lock, PLAN 61);
 *  - eac_set_hooks afterwards hands the module's code range to the caller
 *    (ntdll, when Wine starts in that process).
 * Needs /dev/winesud.  Build: see the end of this comment.
 *   cc -O2 -fPIC -shared -o mod.so eac_child_mode.c -DMODULE
 *   cc -o t eac_child_mode.c && ./t <dir>/eac-glibc/libc.so.6 mod.so */
#include <stdint.h>
#ifdef MODULE
static long raw(long nr, long a0, long a1, long a2)
{
    long rax = nr;
    register long rdi __asm__("rdi") = a0, rsi __asm__("rsi") = a1, rdx __asm__("rdx") = a2;
    __asm__ volatile("syscall" : "+a"(rax), "+r"(rdi), "+r"(rsi), "+r"(rdx) : : "rcx", "r11", "memory", "cc");
    return rax;
}
long r_getpid, r_write, r_clock, r_tid, r_comm, r_status, r_dmi;
long ts[2];
char status[2048], dmi[256];
__attribute__((constructor)) static void init(void)
{
    r_getpid = raw(39, 0, 0, 0);
    r_write = raw(1, 2, (long)"module: raw Linux write\n", 24);
    r_clock = raw(228, 1, (long)ts, 0);               /* CLOCK_MONOTONIC */
    r_tid = raw(186, 0, 0, 0);
    /* linprocfs has no comm, and EAC reads TracerPid from status */
    r_comm = raw(257, -100, (long)"/proc/self/comm", 0);
    r_status = raw(257, -100, (long)"/proc/self/status", 0);
    if (r_status >= 0) raw(0, r_status, (long)status, sizeof(status) - 1);
    /* hardware ids by sysfs' real path (EAC, 2026-12-22) */
    r_dmi = raw(257, -100, (long)"/sys/devices/virtual/dmi/id/product_name", 0);
    if (r_dmi >= 0) raw(0, r_dmi, (long)dmi, sizeof(dmi) - 1);
}
/* run on a thread the module starts (through the stand-in's
 * pthread_create): its raw Linux syscalls must be handled too (PLAN 59) */
long t_getpid, t_tid;
void *module_thread(void *a)
{
    t_getpid = raw(39, 0, 0, 0);
    t_tid = raw(186, 0, 0, 0);
    return a;
}
#else
#include <dlfcn.h>
#include <errno.h>
#include <link.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <kenv.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/thr.h>
#include <unistd.h>

static uintptr_t got_lo, got_hi;
static void loading(int on) { (void)on; }
static void add_range(uintptr_t s, uintptr_t e) { if (!got_lo) { got_lo = s; got_hi = e; } }

/* r_debug_state hook like EAC's (PLAN 61): rtld calls it from dlopen with
 * its bind lock held; the hook calls the stand-in's dl_iterate_phdr and
 * dladdr, which must not wait for that lock. */
static int (*hk_iter)(int (*)(struct dl_phdr_info *, size_t, void *), void *);
static int (*hk_dladdr)(const void *, Dl_info *);
static volatile int hk_calls, hk_objs, hk_addr_ok;
static void *hk_target;                                    /* an address in libc.so.7 */
static int hk_count(struct dl_phdr_info *i, size_t n, void *d) { (void)i; (void)n; (void)d; hk_objs++; return 0; }
static void hook_body(void)
{
    Dl_info di;
    hk_calls++;
    hk_iter(hk_count, NULL);
    if (hk_dladdr(hk_target, &di) && di.dli_fbase && di.dli_fname && strstr(di.dli_fname, "libc.so")) hk_addr_ok = 1;
}
/* reached by a jmp from r_debug_state: returns straight to rtld's caller */
static void hook_entry(void) { hook_body(); }
static int hook_rdebug(void *standin, void **undo_page, unsigned char *saved)
{
    unsigned char *f = dlvsym(RTLD_DEFAULT, "r_debug_state", "FBSD_1.0"), *t;
    void *pg;
    int32_t rel;
    if (!f) return 0;
    hk_iter = (int (*)(int (*)(struct dl_phdr_info *, size_t, void *), void *))dlvsym(standin, "dl_iterate_phdr", "GLIBC_2.2.5");
    hk_dladdr = (int (*)(const void *, Dl_info *))dlvsym(standin, "dladdr", "GLIBC_2.2.5");
    hk_target = dlvsym(RTLD_DEFAULT, "strlen", "FBSD_1.0");
    /* EAC_TEST_REAL_ITER=1: FreeBSD's own dl_iterate_phdr in the hook, to
     * show the deadlock this guards against (the test then hangs and the
     * alarm ends it) */
    if (getenv("EAC_TEST_REAL_ITER")) hk_iter = dl_iterate_phdr;
    if (!hk_iter || !hk_dladdr || !hk_target) return 0;
    /* trampoline within +-2 GB of rtld: movabs rax, hook_entry; jmp rax */
    t = mmap((void *)(((uintptr_t)f & ~0xfffUL) - 0x100000), 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
             MAP_PRIVATE | MAP_ANON, -1, 0);
    if (t == MAP_FAILED || (intptr_t)(t - (f + 5)) != (int32_t)(t - (f + 5))) return 0;
    t[0] = 0x48; t[1] = 0xb8; { uintptr_t h = (uintptr_t)hook_entry; memcpy(t + 2, &h, 8); } t[10] = 0xff; t[11] = 0xe0;
    pg = (void *)((uintptr_t)f & ~0xfffUL);
    if (mprotect(pg, 8192, PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
    memcpy(saved, f, 5);
    rel = (int32_t)(t - (f + 5));
    f[0] = 0xe9; memcpy(f + 1, &rel, 4);
    *undo_page = f;
    return 1;
}

int main(int c, char **v)
{
    struct { void (*loading)(int); void (*add_range)(uintptr_t, uintptr_t); } hooks = { loading, add_range };
    void *standin, *h;
    void *(*ldlopen)(const char *, int);
    void *(*ldlsym)(void *, const char *);
    void (*set_hooks)(const void *);
    char path[64], buf[65536];
    int fd, src, ok = 1;
    ssize_t n;
    long tid, *r;

    if (c < 3) { puts("usage: t <eac-glibc/libc.so.6> <mod.so>"); return 2; }
    if (!(standin = dlopen(v[1], RTLD_NOW | RTLD_LOCAL))) { puts(dlerror()); return 2; }
    ldlopen = (void *(*)(const char *, int))dlvsym(standin, "dlopen", "GLIBC_2.2.5");
    set_hooks = (void (*)(const void *))dlvsym(standin, "eac_set_hooks", "GLIBC_2.2.5");
    /* the module's own lookups go through the stand-in (glibc semantics:
     * the dlopen handle is a struct link_map, PLAN 69) */
    ldlsym = (void *(*)(void *, const char *))dlvsym(standin, "dlsym", "GLIBC_2.2.5");
    if (!ldlopen || !ldlsym || !set_hooks) { puts("stand-in exports missing"); return 2; }
    /* the module in a memfd, as EAC writes it */
    fd = memfd_create("eac-test-module", 0);
    if ((src = open(v[2], O_RDONLY)) < 0) { perror(v[2]); return 2; }
    while ((n = read(src, buf, sizeof(buf))) > 0) write(fd, buf, n);
    close(src);
    snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    if (!(h = ldlopen(path, 2))) { puts("module dlopen failed"); return 1; }
    printf("dlopen handle is a link_map: l_name \"%s\"\n", ((struct link_map *)h)->l_name ? ((struct link_map *)h)->l_name : "(null)");
    ok &= ((struct link_map *)h)->l_name != NULL;
    thr_self(&tid);
    r = ldlsym(h, "r_getpid"); printf("getpid %ld (want %d)\n", *r, (int)getpid()); ok &= *r == getpid();
    r = ldlsym(h, "r_write");  printf("write %ld (want 24)\n", *r); ok &= *r == 24;
    r = ldlsym(h, "r_clock");  printf("clock_gettime %ld (want 0)\n", *r); ok &= *r == 0;
    r = ldlsym(h, "ts");       printf("  time %ld.%09ld\n", r[0], r[1]); ok &= r[0] > 0 || r[1] > 0;
    r = ldlsym(h, "r_tid");    printf("gettid %ld (want %ld)\n", *r, tid); ok &= *r == tid;
    r = ldlsym(h, "r_comm");   printf("open /proc/self/comm %ld (want an fd)\n", *r); ok &= *r >= 0;
    r = ldlsym(h, "r_status"); printf("open /proc/self/status %ld (want an fd)\n", *r); ok &= *r >= 0;
    ok &= strstr((char *)ldlsym(h, "status"), "TracerPid:\t") != NULL;
    printf("  status has TracerPid: %s\n", strstr((char *)ldlsym(h, "status"), "TracerPid:\t") ? "yes" : "no");
    {
        char want[256] = "";
        int (*mfd)(const char *, unsigned int);
        int m;
        if (kenv(KENV_GET, "smbios.system.product", want, sizeof(want) - 1) > 0) strcat(want, "\n");
        r = ldlsym(h, "r_dmi");
        printf("open dmi product_name %ld, text \"%.*s\" (want \"%.*s\")\n", *r,
               (int)strcspn((char *)ldlsym(h, "dmi"), "\n"), (char *)ldlsym(h, "dmi"), (int)strcspn(want, "\n"), want);
        ok &= *r >= 0 && !strcmp((char *)ldlsym(h, "dmi"), want);
        /* glibc memfd_create@GLIBC_2.27 (libc6-shim's aborts); NOEXEC_SEAL 8 dropped */
        mfd = (int (*)(const char *, unsigned int))dlvsym(standin, "memfd_create", "GLIBC_2.27");
        m = mfd ? mfd("eac-test", 1 | 8) : -1;
        printf("memfd_create@GLIBC_2.27 %d, cloexec %d (want an fd, 1)\n", m, m >= 0 ? !!(fcntl(m, F_GETFD) & FD_CLOEXEC) : -1);
        ok &= m >= 0 && (fcntl(m, F_GETFD) & FD_CLOEXEC);
    }
    {
        /* libc6-shim stubs replaced by the stand-in (PLAN 56): Linux mmap
         * with MAP_NORESERVE (the shim asserted), glibc 2.33 fstat64 (the
         * shim aborts) filling the Linux struct stat (st_size at 48). */
        void *(*lmmap)(void *, size_t, int, int, int, long) =
            (void *(*)(void *, size_t, int, int, int, long))dlvsym(standin, "mmap", "GLIBC_2.2.5");
        int (*lfstat)(int, void *) = (int (*)(int, void *))dlvsym(standin, "fstat64", "GLIBC_2.33");
        int (*lstat_)(const char *, void *) = (int (*)(const char *, void *))dlvsym(standin, "stat", "GLIBC_2.33");
        char *(*gt)(const char *, const char *) = (char *(*)(const char *, const char *))dlvsym(standin, "dgettext", "GLIBC_2.2.5");
        unsigned char lst[144];
        void *p = lmmap ? lmmap(NULL, 65536, 3, 0x22 | 0x4000 | 0x8000, -1, 0) : NULL;
        int fd2 = open(v[2], O_RDONLY), rs;
        long long size = -1;
        printf("mmap@GLIBC_2.2.5 NORESERVE|POPULATE -> %p (want memory)\n", p);
        ok &= p != NULL && p != (void *)-1;
        if (p && p != (void *)-1) { ((char *)p)[65535] = 1; munmap(p, 65536); }
        rs = lfstat ? lfstat(fd2, lst) : -9;
        memcpy(&size, lst + 48, 8);
        printf("fstat64@GLIBC_2.33 = %d, Linux st_size %lld (want 0, %lld)\n", rs, size, (long long)lseek(fd2, 0, SEEK_END));
        ok &= rs == 0 && size == lseek(fd2, 0, SEEK_END);
        rs = lstat_ ? lstat_("/nonexistent/x", lst) : -9;
        printf("stat@GLIBC_2.33 missing file = %d errno %d (want -1, 2)\n", rs, errno);
        ok &= rs == -1 && errno == 2;
        printf("dgettext -> \"%s\" (want \"hello\")\n", gt ? gt("d", "hello") : "(missing)");
        ok &= gt && !strcmp(gt("d", "hello"), "hello");
        close(fd2);
    }
    {
        /* SCHED_IDLE / SCHED_BATCH (the shim asserted, PLAN 57): Linux
         * priority ranges; set goes through the shim (loaded here like the
         * module's own dependency), as SCHED_OTHER. */
        int (*pmax)(int) = (int (*)(int))dlvsym(standin, "sched_get_priority_max", "GLIBC_2.2.5");
        int (*pmin)(int) = (int (*)(int))dlvsym(standin, "sched_get_priority_min", "GLIBC_2.2.5");
        int (*setp)(unsigned long, int, const int *) =
            (int (*)(unsigned long, int, const int *))dlvsym(standin, "pthread_setschedparam", "GLIBC_2.2.5");
        int zero = 0, one = 1, a, b, c, d;
        void *shim = dlopen("/usr/local/lib/libc6-shim/libc6.so", RTLD_LAZY | RTLD_LOCAL);
        a = pmax ? pmax(5) : -9; b = pmin ? pmin(1) : -9;
        c = setp ? setp((unsigned long)pthread_self(), 5, &zero) : -9;
        d = setp ? setp((unsigned long)pthread_self(), 3, &one) : -9;
        printf("sched max(IDLE) %d min(FIFO) %d (want 0 1); setschedparam IDLE %d, BATCH prio 1 %d (want %s, 22)\n",
               a, b, c, d, shim ? "0" : "38 without the shim");
        ok &= a == 0 && b == 1 && d == 22 && (shim ? c == 0 : c == 38);
    }
    if (dlopen("/usr/local/lib/libc6-shim/libc6.so", RTLD_LAZY | RTLD_NOLOAD))
    {
        /* a module thread: started through pthread_create@GLIBC_2.34 */
        int (*pc)(unsigned long *, const void *, void *(*)(void *), void *) =
            (int (*)(unsigned long *, const void *, void *(*)(void *), void *))dlvsym(standin, "pthread_create", "GLIBC_2.34");
        void *(*fn)(void *) = (void *(*)(void *))ldlsym(h, "module_thread");
        unsigned long th = 0;
        int rc = pc && fn ? pc(&th, NULL, fn, NULL) : -9;
        if (rc == 0) pthread_join((pthread_t)th, NULL);
        printf("module thread: create %d, raw getpid %ld (want %d), raw gettid %ld (want a thread id)\n",
               rc, *(long *)ldlsym(h, "t_getpid"), (int)getpid(), *(long *)ldlsym(h, "t_tid"));
        ok &= rc == 0 && *(long *)ldlsym(h, "t_getpid") == getpid() && *(long *)ldlsym(h, "t_tid") > 100000;
    }
    if (dlopen("/usr/local/lib/libc6-shim/libc6.so", RTLD_LAZY | RTLD_NOLOAD))
    {
        /* shim asserts pre-checked from its source (PLAN 58): each call
         * must return, not abort the process */
        unsigned long (*gav)(unsigned long) = (unsigned long (*)(unsigned long))dlvsym(standin, "getauxval", "GLIBC_2.16");
        int (*lopen)(const char *, int, ...) = (int (*)(const char *, int, ...))dlvsym(standin, "open", "GLIBC_2.2.5");
        int (*gai)(const char *, const char *, const void *, void **) =
            (int (*)(const char *, const char *, const void *, void **))dlvsym(standin, "getaddrinfo", "GLIBC_2.2.5");
        int (*lconn)(int, const void *, unsigned int) = (int (*)(int, const void *, unsigned int))dlvsym(standin, "connect", "GLIBC_2.2.5");
        long (*lsend)(int, const void *, size_t, int) = (long (*)(int, const void *, size_t, int))dlvsym(standin, "send", "GLIBC_2.2.5");
        int hints[12] = { 0x400 | 0x4, 2, 1, 0 };          /* NUMERICSERV|NUMERICHOST, AF_INET, SOCK_STREAM */
        unsigned char sa[128] = { 2, 0, 0, 1, 127, 0, 0, 1 };   /* Linux sockaddr_in 127.0.0.1:1 */
        void *res = NULL;
        int fo, g, sv[2], cs, cr;
        long sn;
        printf("getauxval PAGESZ %lu HWCAP %#lx RANDOM %s\n", gav(6), gav(16), gav(25) ? "set" : "0");
        ok &= gav(6) == (unsigned long)getpagesize() && gav(16) != 0 && gav(25) != 0;
        fo = lopen(v[2], 0x20000 | 0x80000);               /* O_NOFOLLOW|O_CLOEXEC (shim asserted) */
        printf("open O_NOFOLLOW %d (want an fd)\n", fo); ok &= fo >= 0;
        g = gai("127.0.0.1", "80", hints, &res);
        printf("getaddrinfo NUMERICSERV %d (want 0)\n", g); ok &= g == 0 && res;
        cs = socket(AF_INET, SOCK_STREAM, 0);
        cr = lconn(cs, sa, sizeof(sa));                    /* sockaddr_storage length */
        printf("connect len 128 -> %d errno %d (want -1, 111 refused)\n", cr, errno); ok &= cr == -1;
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        sn = lsend(sv[0], "x", 1, 0x8000 | 0x4000);         /* MSG_MORE|MSG_NOSIGNAL */
        printf("send MSG_MORE %ld (want 1)\n", sn); ok &= sn == 1;
    }
    {
        void *f = NULL, *lib;
        unsigned char saved[5];
        if (hook_rdebug(standin, &f, saved))
        {
            alarm(10);                                         /* a deadlock ends the test */
            lib = dlopen("libz.so.6", RTLD_NOW);
            alarm(0);
            memcpy(f, saved, 5);                               /* unhook */
            printf("dlopen under an r_debug_state hook: %s; hook ran %d times, saw %d objects, dladdr %s\n",
                   lib ? "returned" : dlerror(), hk_calls, hk_objs, hk_addr_ok ? "ok" : "failed");
            ok &= lib && hk_calls > 0 && hk_objs > 0 && hk_addr_ok;
        }
        else { puts("could not hook r_debug_state"); ok = 0; }
    }
    set_hooks(&hooks);
    printf("handed range %#lx-%#lx (want the module's code)\n", (unsigned long)got_lo, (unsigned long)got_hi);
    ok &= got_lo && (uintptr_t)ldlsym(h, "r_getpid") != 0 && got_hi > got_lo;
    {
        /* PLAN 71: /proc/modules in Linux format from the real module list
         * (linprocfs leaves it empty); winesud is loaded for this test */
        int (*lopen)(const char *, int, ...) = (int (*)(const char *, int, ...))dlvsym(standin, "open", "GLIBC_2.2.5");
        char mods[4096] = "";
        int mf = lopen ? lopen("/proc/modules", 0) : -1;
        ssize_t mn = mf >= 0 ? read(mf, mods, sizeof(mods) - 1) : -1;
        if (mn > 0) mods[mn] = 0;
        printf("/proc/modules fd %d, %zd bytes, winesud line %s (want >0, yes)\n", mf, mn, strstr(mods, "winesud ") ? "yes" : "no");
        ok &= mn > 0 && strstr(mods, "winesud ") && strstr(mods, " Live 0x0000000000000000");
        if (mf >= 0) close(mf);
        {
            /* the module also imports fopen/fopen64 (shim's: FreeBSD fopen, no /proc) */
            FILE *(*lfopen)(const char *, const char *) = (FILE *(*)(const char *, const char *))dlvsym(standin, "fopen", "GLIBC_2.2.5");
            FILE *mfp = lfopen ? lfopen("/proc/modules", "r") : NULL;
            char line[256] = "";
            int got = mfp && fgets(line, sizeof(line), mfp) != NULL;
            printf("fopen(/proc/modules) %s, first line \"%.*s\" (want a module line)\n", mfp ? "ok" : "NULL", (int)strcspn(line, "\n"), line);
            ok &= got && strstr(line, " - Live ");
            if (mfp) fclose(mfp);
        }
    }
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
#endif
