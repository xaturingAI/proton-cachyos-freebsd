/* Test (PLAN 84): /proc/self/fd/N links and glibc syscall() for EAC's
 * module, through the glibc stand-in (eac-glibc/libc.so.6).
 * Before: libc6-shim's readlink("/proc/self/fd/N") failed with EACCES and
 * the raw Linux readlink (via linprocfs) with EINVAL, so the module could
 * not tell which file an fd is (e.g. the fd its mmap hook sees when Wine
 * maps a DLL).  Checks, all through the stand-in's glibc-versioned symbols:
 *  1. readlink /proc/self/fd/N and /proc/<pid>/fd/N of a file: its path;
 *  2. a memfd: "/memfd:<name> (deleted)"; a socket: "socket:[ino]";
 *  3. a closed fd: -1 ENOENT; readlinkat(AT_FDCWD, ...) same as readlink;
 *  4. realpath(/proc/self/fd/N): the file's path;
 *  5. glibc syscall(): Linux readlink (89) of /proc/self/fd/N, getpid (39),
 *     gettid (186) as Linux numbers; a number nobody emulates fails with
 *     -1 ENOSYS (libc6-shim's syscall() aborts the process); memfd_create
 *     (319) names show up in readlink;
 *  6. readlink of a normal path (/proc/self/exe) still goes to the shim.
 * Build and run (c6-shim-env sets the libmap the shim needs):
 *   cc -o eac_proc_fd eac_proc_fd.c
 *   c6-shim-env ./eac_proc_fd <dir>/eac-glibc/libc.so.6 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/event.h>
#include <sys/eventfd.h>
#include <unistd.h>

static int ok = 1;
static void check(const char *what, int cond, const char *got)
{
    printf("%-52s %s (%s)\n", what, cond ? "ok" : "FAIL", got);
    ok &= cond;
}

int main(int argc, char **argv)
{
    ssize_t (*rl)(const char *, char *, size_t);
    ssize_t (*rlat)(int, const char *, char *, size_t);
    char *(*rp)(const char *, char *);
    long (*sc)(long, ...);
    int (*mfc)(const char *, unsigned int);
    char p[128], b[PATH_MAX], want[PATH_MAX], r[PATH_MAX], *res;
    const char *file = "/usr/local/proton-cachyos/proton";
    void *shim, *h;
    int fd, mfd, sfd;
    ssize_t n;
    long v;

    if (argc < 2) { puts("usage: c6-shim-env eac_proc_fd <eac-glibc/libc.so.6>"); return 2; }
    if (!(shim = dlopen("/usr/local/lib/libc6-shim/libc6.so", RTLD_NOW | RTLD_GLOBAL))) { puts(dlerror()); return 2; }
    if (!(h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL))) { puts(dlerror()); return 2; }
    rl = (ssize_t (*)(const char *, char *, size_t))dlvsym(h, "readlink", "GLIBC_2.2.5");
    rlat = (ssize_t (*)(int, const char *, char *, size_t))dlvsym(h, "readlinkat", "GLIBC_2.4");
    rp = (char *(*)(const char *, char *))dlvsym(h, "realpath", "GLIBC_2.3");
    sc = (long (*)(long, ...))dlvsym(h, "syscall", "GLIBC_2.2.5");
    mfc = (int (*)(const char *, unsigned int))dlvsym(h, "memfd_create", "GLIBC_2.27");
    if (!rl || !rlat || !rp || !sc || !mfc) { puts("stand-in exports missing (readlink/readlinkat/realpath/syscall)"); return 2; }
    if (!realpath(file, want)) { perror(file); return 2; }

    /* 1 */
    fd = open(file, O_RDONLY);
    snprintf(p, sizeof(p), "/proc/self/fd/%d", fd);
    n = rl(p, b, sizeof(b) - 1); b[n > 0 ? n : 0] = 0;
    check("1a. readlink /proc/self/fd/N of a file", n == (ssize_t)strlen(want) && !strcmp(b, want), b);
    snprintf(p, sizeof(p), "/proc/%d/fd/%d", (int)getpid(), fd);
    n = rl(p, b, sizeof(b) - 1); b[n > 0 ? n : 0] = 0;
    check("1b. readlink /proc/<pid>/fd/N", !strcmp(b, want), b);
    n = rl(p, b, 4);
    check("1c. short buffer: truncated, no NUL (Linux)", n == 4 && !memcmp(b, want, 4), "4 bytes");

    /* 2 */
    mfd = mfc("eacmod", 0);                 /* the module's memfd_create@GLIBC_2.27 */
    snprintf(p, sizeof(p), "/proc/self/fd/%d", mfd);
    n = rl(p, b, sizeof(b) - 1); b[n > 0 ? n : 0] = 0;
    check("2a. memfd: /memfd:eacmod (deleted)", !strcmp(b, "/memfd:eacmod (deleted)"), b);
    sfd = socket(AF_INET, SOCK_STREAM, 0);
    snprintf(p, sizeof(p), "/proc/self/fd/%d", sfd);
    n = rl(p, b, sizeof(b) - 1); b[n > 0 ? n : 0] = 0;
    check("2b. socket: socket:[ino]", !strncmp(b, "socket:[", 8) && b[n - 1] == ']', b);
    {
        int kq = kqueue(), ev = eventfd(0, 0);                /* PLAN 87 */
        snprintf(p, sizeof(p), "/proc/self/fd/%d", kq);
        n = rl(p, b, sizeof(b) - 1); b[n > 0 ? n : 0] = 0;
        check("2c. kqueue (the shim's epoll): anon_inode:[eventpoll]", !strcmp(b, "anon_inode:[eventpoll]"), b);
        snprintf(p, sizeof(p), "/proc/self/fd/%d", ev);
        n = rl(p, b, sizeof(b) - 1); b[n > 0 ? n : 0] = 0;
        check("2d. eventfd: anon_inode:[eventfd]", !strcmp(b, "anon_inode:[eventfd]"), b);
    }

    /* 3 */
    errno = 0;
    n = rl("/proc/self/fd/987", b, sizeof(b));
    snprintf(r, sizeof(r), "%zd errno %d", n, errno);
    check("3a. closed fd: -1 ENOENT", n == -1 && errno == ENOENT, r);
    snprintf(p, sizeof(p), "/proc/self/fd/%d", fd);
    n = rlat(AT_FDCWD, p, b, sizeof(b) - 1); b[n > 0 ? n : 0] = 0;
    check("3b. readlinkat(AT_FDCWD, /proc/self/fd/N)", !strcmp(b, want), b);

    /* 4 */
    res = rp(p, r);
    check("4.  realpath(/proc/self/fd/N)", res && !strcmp(r, want), res ? r : strerror(errno));

    /* 5 */
    n = sc(89L, p, b, (long)sizeof(b) - 1); b[n > 0 ? n : 0] = 0;
    check("5a. syscall(89 readlink, /proc/self/fd/N)", !strcmp(b, want), b);
    v = sc(39L);
    snprintf(r, sizeof(r), "%ld vs %d", v, (int)getpid());
    check("5b. syscall(39 getpid)", v == getpid(), r);
    v = sc(186L);
    snprintf(r, sizeof(r), "%ld", v);
    check("5c. syscall(186 gettid) is a thread id", v > 0, r);
    errno = 0;
    v = sc(449L, 0L, 0L, 0L);
    snprintf(r, sizeof(r), "%ld errno %d", v, errno);
    check("5d. syscall(449, not emulated): -1 ENOSYS, no abort", v == -1 && errno == 38, r);
    v = sc(319L, "viaraw", 0L);
    snprintf(p, sizeof(p), "/proc/self/fd/%ld", v);
    n = rl(p, b, sizeof(b) - 1); b[n > 0 ? n : 0] = 0;
    check("5e. syscall(319 memfd_create) then readlink", !strcmp(b, "/memfd:viaraw (deleted)"), b);

    /* 6 */
    n = rl("/proc/self/exe", b, sizeof(b) - 1); b[n > 0 ? n : 0] = 0;
    check("6.  readlink /proc/self/exe (shim path)", n > 0 && strstr(b, "eac_proc_fd"), b);

    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
