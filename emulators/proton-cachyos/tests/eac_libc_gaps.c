/* Test (PLAN 137): glibc functions EAC's Linux module imports that went
 * straight to libc6-shim and answered as FreeBSD or aborted the process.
 * The stand-in (eac-glibc/libc.so.6) now serves them under glibc's names.
 *  1. uname@GLIBC_2.2.5: the shim said sysname "FreeBSD" while the module's
 *     raw uname syscall (63, our emulator) says "Linux": two answers about
 *     the OS in one process.  Now both say Linux, same release.
 *  2. signal@GLIBC_2.2.5: the shim asserted (abort) on every Linux signal
 *     whose number differs (SIGBUS 7, SIGUSR1 10, SIGUSR2 12, SIGCHLD 17,
 *     SIGCONT, SIGSTOP, SIGTSTP, SIGURG, SIGIO, SIGSYS, real-time 34-64)
 *     and passed SIGSTKFLT 16 on as FreeBSD's SIGURG.  Now Linux numbers
 *     map, the handler is called with the Linux number, 16 is EINVAL.
 *  3. ioctl@GLIBC_2.2.5: the shim aborted on any request it does not list
 *     ("shim_ioctl_impl(...) is not implemented").  Now unknown requests
 *     return -1 ENOTTY (25), as the module's raw ioctl syscall already
 *     does; FIONREAD still answers.
 *  5. readlink of /proc/self/fd/N for a file under /compat/linux (Steam's
 *     /dev/shm objects) said /compat/linux/dev/shm/...; now /dev/shm/... (PLAN 138)
 *  4. opendir@GLIBC_2.2.5: errno came back in FreeBSD numbers (ELOOP 62 =
 *     Linux ECOMM, ENAMETOOLONG 63 = Linux ENOSR).  Now Linux 40 / 36.
 * Build and run:
 *   cc -o eac_libc_gaps eac_libc_gaps.c
 *   c6-shim-env ./eac_libc_gaps <dir>/eac-glibc/libc.so.6 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int ok = 1;
static void check(const char *what, int cond, const char *got)
{
    printf("%-58s %s (%s)\n", what, cond ? "ok" : "FAIL", got);
    ok &= cond;
}

static volatile int got_sig = -1;
static void on_sig(int s) { got_sig = s; }

/* Linux struct new_utsname: 6 x char[65] */
struct lnx_utsname { char f[6][65]; };

int main(int argc, char **argv)
{
    int (*l_uname)(struct lnx_utsname *);
    void (*(*l_signal)(int, void (*)(int)))(int);
    int (*l_ioctl)(int, unsigned long, ...);
    void *(*l_opendir)(const char *);
    struct lnx_utsname u;
    void *sh, *sl, *d;
    int *(*errloc)(void);
    char b[256], dir[64], path[1200];
    void (*old)(int);
    int p[2], n, r, e, *lerr;

    if (argc < 2) { puts("usage: c6-shim-env eac_libc_gaps <eac-glibc/libc.so.6>"); return 2; }
    if (!(sh = dlopen("/usr/local/lib/libc6-shim/libc6.so", RTLD_NOW | RTLD_GLOBAL))) { puts(dlerror()); return 2; }
    if (!(sl = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL))) { puts(dlerror()); return 2; }
    l_uname = (int (*)(struct lnx_utsname *))dlvsym(sl, "uname", "GLIBC_2.2.5");
    l_signal = (void (*(*)(int, void (*)(int)))(int))dlvsym(sl, "signal", "GLIBC_2.2.5");
    l_ioctl = (int (*)(int, unsigned long, ...))dlvsym(sl, "ioctl", "GLIBC_2.2.5");
    l_opendir = (void *(*)(const char *))dlvsym(sl, "opendir", "GLIBC_2.2.5");
    /* glibc errno as the module sees it: the shim's __errno_location */
    if (!(errloc = (int *(*)(void))dlvsym(sh, "__errno_location", "GLIBC_2.2.5"))) { puts("no shim __errno_location"); return 2; }
    lerr = errloc();

    /* 1. uname */
    snprintf(b, sizeof(b), "%s", l_uname ? "present" : "missing");
    check("uname@GLIBC_2.2.5 exported by the stand-in", l_uname != NULL, b);
    if (l_uname)
    {
        memset(&u, 0x55, sizeof(u));
        r = l_uname(&u);
        snprintf(b, sizeof(b), "r=%d sysname=%.20s release=%.20s machine=%.20s", r, u.f[0], u.f[2], u.f[4]);
        check("uname: Linux, release 6.12.0, x86_64 (same as syscall 63)",
              r == 0 && !strcmp(u.f[0], "Linux") && !strcmp(u.f[2], "6.12.0") && !strcmp(u.f[4], "x86_64"), b);
        check("uname: nodename = gethostname()", gethostname(b, sizeof(b)) == 0 && !strcmp(u.f[1], b), u.f[1]);
    }

    /* 2. signal: Linux numbers in, Linux number to the handler */
    snprintf(b, sizeof(b), "%s", l_signal ? "present" : "missing");
    check("signal@GLIBC_2.2.5 exported by the stand-in", l_signal != NULL, b);
    if (l_signal)
    {
        old = l_signal(10, on_sig);                     /* Linux SIGUSR1 */
        kill(getpid(), SIGUSR1);                        /* FreeBSD SIGUSR1 = 30 */
        snprintf(b, sizeof(b), "old=%p handler got %d", (void *)old, got_sig);
        check("signal(10 = Linux SIGUSR1): handler gets 10, no abort", old != SIG_ERR && got_sig == 10, b);
        old = l_signal(10, SIG_DFL);
        snprintf(b, sizeof(b), "old=%p", (void *)old);
        check("signal(10, SIG_DFL) returns the Linux handler", old == on_sig, b);
        got_sig = -1;
        old = l_signal(34, on_sig);                     /* Linux SIGRTMIN */
        kill(getpid(), SIGRTMIN);
        snprintf(b, sizeof(b), "old=%p handler got %d", (void *)old, got_sig);
        check("signal(34 = Linux SIGRTMIN): FreeBSD SIGRTMIN, gets 34", old != SIG_ERR && got_sig == 34, b);
        l_signal(34, SIG_DFL);
        old = l_signal(17, SIG_IGN);                    /* Linux SIGCHLD */
        snprintf(b, sizeof(b), "old=%p", (void *)old);
        check("signal(17 = Linux SIGCHLD, SIG_IGN) accepted", old != SIG_ERR, b);
        l_signal(17, SIG_DFL);
        *lerr = 0;
        old = l_signal(16, on_sig);                     /* Linux SIGSTKFLT: none here */
        e = *lerr;
        snprintf(b, sizeof(b), "old=%p errno=%d", (void *)old, e);
        check("signal(16 = SIGSTKFLT): SIG_ERR EINVAL, not FreeBSD SIGURG", old == SIG_ERR && e == 22, b);
    }

    /* 3. ioctl */
    snprintf(b, sizeof(b), "%s", l_ioctl ? "present" : "missing");
    check("ioctl@GLIBC_2.2.5 exported by the stand-in", l_ioctl != NULL, b);
    if (l_ioctl && pipe(p) == 0)
    {
        n = -1;
        write(p[1], "abc", 3);
        r = l_ioctl(p[0], 0x541b, &n);                  /* Linux FIONREAD */
        snprintf(b, sizeof(b), "r=%d n=%d", r, n);
        check("ioctl(FIONREAD) on a pipe with 3 bytes = 3", r == 0 && n == 3, b);
        /* unknown request: run in a child, the old shim aborts */
        pid_t c = fork();
        if (c == 0)
        {
            char t[64];
            *lerr = 0;
            r = l_ioctl(p[0], 0x5401, t);               /* Linux TCGETS on a pipe */
            _exit(r == -1 && *lerr == 25 ? 0 : 1);
        }
        r = -1;
        waitpid(c, &r, 0);
        snprintf(b, sizeof(b), "child status %#x", r);
        check("ioctl(TCGETS) on a pipe: -1 ENOTTY 25, no abort", WIFEXITED(r) && WEXITSTATUS(r) == 0, b);
        close(p[0]); close(p[1]);
    }

    /* 4. opendir errno in Linux numbers */
    snprintf(b, sizeof(b), "%s", l_opendir ? "present" : "missing");
    check("opendir@GLIBC_2.2.5 exported by the stand-in", l_opendir != NULL, b);
    if (l_opendir)
    {
        snprintf(dir, sizeof(dir), "/tmp/eac_libc_gaps.%d", (int)getpid());
        snprintf(path, sizeof(path), "%s/loop", dir);
        mkdir(dir, 0700);
        symlink("loop", path);
        *lerr = 0;
        d = l_opendir(path);
        e = *lerr;
        snprintf(b, sizeof(b), "d=%p errno=%d", d, e);
        check("opendir(symlink loop): NULL errno 40 (Linux ELOOP)", d == NULL && e == 40, b);
        memset(path, 'a', sizeof(path) - 1);
        path[0] = '/';
        path[sizeof(path) - 1] = 0;
        *lerr = 0;
        d = l_opendir(path);
        e = *lerr;
        snprintf(b, sizeof(b), "d=%p errno=%d", d, e);
        check("opendir(1199-byte name): NULL errno 36 (Linux ENAMETOOLONG)", d == NULL && e == 36, b);
        snprintf(path, sizeof(path), "%s/loop", dir);
        unlink(path);
        rmdir(dir);
    }

    /* 5. (PLAN 138) a file under the Linuxulator root, as Steam's
     * /dev/shm/u1001-Shm_* objects are: readlink(/proc/self/fd/N) must name
     * it /dev/shm/..., not /compat/linux/dev/shm/... */
    {
        ssize_t (*l_readlink)(const char *, char *, size_t) =
            (ssize_t (*)(const char *, char *, size_t))dlvsym(sl, "readlink", "GLIBC_2.2.5");
        char shm[128], want[128], fdp[64], got[512];
        int fd;
        ssize_t n2;

        snprintf(shm, sizeof(shm), "/compat/linux/dev/shm/eac_libc_gaps.%d", (int)getpid());
        snprintf(want, sizeof(want), "/dev/shm/eac_libc_gaps.%d", (int)getpid());
        fd = open(shm, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (!l_readlink || fd < 0)
            check("readlink of a /compat/linux/dev/shm file", 0, l_readlink ? "cannot create the file" : "readlink missing");
        else
        {
            snprintf(fdp, sizeof(fdp), "/proc/self/fd/%d", fd);
            n2 = l_readlink(fdp, got, sizeof(got) - 1);
            got[n2 > 0 ? n2 : 0] = 0;
            check("readlink(/proc/self/fd/N) of Steam-style shm = /dev/shm/...", n2 > 0 && !strcmp(got, want), got);
            close(fd);
            unlink(shm);
        }
    }

    puts(ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
