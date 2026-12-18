/* Test: libeac-netfix.so sysconf@GLIBC_2.2.5 answers Linux _SC_ numbers (PLAN 39).
 * Native FreeBSD program: cc -o t eac_netfix_sysconf.c && ./t <path>/libeac-netfix.so */
#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>
int main(int c, char **v) {
    void *h = dlopen(v[1], RTLD_NOW); if (!h) { puts(dlerror()); return 1; }
    long (*f)(int) = (long(*)(int))dlvsym(h, "sysconf", "GLIBC_2.2.5");
    long (*g)(int) = (long(*)(int))dlvsym(h, "__sysconf", "GLIBC_2.2.5");
    int ok = f && g;
    ok &= f(4) == sysconf(_SC_OPEN_MAX);           /* Linux _SC_OPEN_MAX */
    ok &= f(30) == sysconf(_SC_PAGESIZE);
    ok &= f(84) == sysconf(_SC_NPROCESSORS_ONLN);
    ok &= f(85) == sysconf(_SC_PHYS_PAGES);
    ok &= f(86) > 0 && g(4) == f(4);
    errno = 0; ok &= f(9999) == -1 && errno == EINVAL;
    printf("OPEN_MAX %ld PAGESIZE %ld NCPU %ld AVPHYS %ld -> %s\n", f(4), f(30), f(84), f(86), ok ? "PASS" : "FAIL");
    return !ok;
}
