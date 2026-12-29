/* Test (PLAN 52): when EAC's child re-execs our own binary through
 * execve@GLIBC_2.2.5 (libeac-netfix.so), the new program must start with
 * our glibc stand-in (eac-glibc/libc.so.6) mapped, as glibc is on Linux,
 * while FreeBSD's own dlopen keeps working unchanged in it (the stand-in's
 * symbols are GLIBC_2.2.5-only, so RTLD_NOLOAD etc. still mean FreeBSD's).
 * Other execs are not changed.
 * PLAN 88: a memfd made through the stand-in (memfd_create@GLIBC_2.27,
 * as EAC's module memfd) keeps its name across that exec: readlink of
 * /proc/self/fd/N in the new program says /memfd:eac-exec-memfd (deleted)
 * (EAC_STANDIN_MEMFDS; the kernel drops memfd names without Hearth's
 * kernel patch).
 * Build the two libraries into <dir>/eac-glibc/ as the port does, then:
 *   cc -o t eac_netfix_exec.c && ./t <dir>/eac-glibc */
#include <sys/types.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <dlfcn.h>
#include <link.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int found;
static int cb(struct dl_phdr_info *i, size_t s, void *d)
{
    (void)s; (void)d;
    if (i->dlpi_name && strstr(i->dlpi_name, "/eac-glibc/libc.so.6")) found = 1;
    return 0;
}

int main(int c, char **v)
{
    char self[PATH_MAX], lib[PATH_MAX];
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1 }, st, ok = 1;
    size_t len = sizeof(self);
    pid_t pid;

    if (c > 1 && !strcmp(v[1], "child"))
    {
        void *standin = NULL;
        dl_iterate_phdr(cb, NULL);
        printf("child: stand-in mapped %d (want 1)\n", found);
        /* FreeBSD semantics intact: NOLOAD of a library not loaded = NULL */
        printf("child: dlopen(libm, NOLOAD) %s (want NULL)\n", dlopen("libm.so.5", RTLD_NOW | RTLD_NOLOAD) ? "loaded" : "NULL");
        ok &= found && !dlopen("libm.so.5", RTLD_NOW | RTLD_NOLOAD) && dlopen("libm.so.5", RTLD_NOW);
        /* EAC's view: dlopen findable in the stand-in under glibc's version */
        if (c > 2) standin = dlopen(v[2], RTLD_NOW | RTLD_NOLOAD);
        ok &= standin && dlvsym(standin, "dlopen", "GLIBC_2.2.5");
        printf("child: stand-in exports dlopen@GLIBC_2.2.5 %d\n", standin && dlvsym(standin, "dlopen", "GLIBC_2.2.5"));
        /* PLAN 67: Wine must not re-exec (that drops EAC's injected module):
         * WINELOADERNOEXEC=1 set, and the 32 MB data limit Wine's own
         * pre_exec would have applied. */
        {
            const char *ne = getenv("WINELOADERNOEXEC");
            struct rlimit rl;
            int lim = getrlimit(RLIMIT_DATA, &rl) == 0 && rl.rlim_cur == 0x02000000;
            printf("child: WINELOADERNOEXEC=%s (want 1), RLIMIT_DATA 32M %d\n", ne ? ne : "(unset)", lim);
            ok &= ne && !strcmp(ne, "1") && lim;
        }
        if (c > 3 && standin)
        {
            ssize_t (*rl)(const char *, char *, size_t) =
                (ssize_t (*)(const char *, char *, size_t))dlvsym(standin, "readlink", "GLIBC_2.2.5");
            char p[64], b[256] = "";
            ssize_t n;
            snprintf(p, sizeof(p), "/proc/self/fd/%s", v[3]);
            n = rl ? rl(p, b, sizeof(b) - 1) : -1;
            b[n > 0 ? n : 0] = 0;
            printf("child: memfd name after exec: %s (want /memfd:eac-exec-memfd (deleted))\n", b);
            ok &= !strcmp(b, "/memfd:eac-exec-memfd (deleted)");
        }
        return ok ? 0 : 1;
    }
    if (c > 1 && !strcmp(v[1], "plain"))
    {
        dl_iterate_phdr(cb, NULL);
        printf("other exec: stand-in mapped %d (want 0), WINELOADERNOEXEC %s (want unset)\n",
               found, getenv("WINELOADERNOEXEC") ? "set" : "unset");
        return found || getenv("WINELOADERNOEXEC");
    }
    if (c < 2) { puts("usage: t <dir>/eac-glibc"); return 2; }
    if (sysctl(mib, 4, self, &len, NULL, 0)) return 2;
    /* netfix first, then the shim: netfix reaches the shim's execve through
     * RTLD_NEXT, which searches objects loaded after it (as in Wine). */
    snprintf(lib, sizeof(lib), "%s/libeac-netfix.so", v[1]);
    void *h = dlopen(lib, RTLD_NOW | RTLD_GLOBAL);
    if (!dlopen("/usr/local/lib/libc6-shim/libc6.so", RTLD_NOW | RTLD_GLOBAL)) { puts(dlerror()); return 2; }
    int (*lexecve)(const char *, char *const[], char *const[]) = h ? dlvsym(h, "execve", "GLIBC_2.2.5") : NULL;
    if (!lexecve) { puts(h ? "no execve@GLIBC_2.2.5" : dlerror()); return 2; }
    snprintf(lib, sizeof(lib), "%s/libc.so.6", v[1]);
    {
        /* the stand-in in this process, as in EAC's bootstrapper child */
        void *si = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
        int (*mfc)(const char *, unsigned int) = si ? (int (*)(const char *, unsigned int))dlvsym(si, "memfd_create", "GLIBC_2.27") : NULL;
        int mfd = mfc ? mfc("eac-exec-memfd", 0) : -1;     /* no MFD_CLOEXEC: inherited */
        char fdarg[16];
        snprintf(fdarg, sizeof(fdarg), "%d", mfd);
        char *argv[] = { self, "child", lib, fdarg, NULL };
        if (!(pid = fork())) { lexecve(self, argv, (char *[]){ "PATH=/bin:/usr/bin", NULL }); _exit(9); }
        waitpid(pid, &st, 0);
        ok &= WIFEXITED(st) && WEXITSTATUS(st) == 0;
    }
    {
        /* another program (a copy of us under another name) is left alone */
        char copy[PATH_MAX];
        snprintf(copy, sizeof(copy), "%s.copy", self);
        if (!(pid = fork())) { execl("/bin/cp", "cp", self, copy, (char *)NULL); _exit(9); }
        waitpid(pid, &st, 0);
        char *argv[] = { copy, "plain", NULL };
        if (!(pid = fork())) { lexecve(copy, argv, (char *[]){ "PATH=/bin:/usr/bin", NULL }); _exit(9); }
        waitpid(pid, &st, 0);
        ok &= WIFEXITED(st) && WEXITSTATUS(st) == 0;
        unlink(copy);
    }
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
