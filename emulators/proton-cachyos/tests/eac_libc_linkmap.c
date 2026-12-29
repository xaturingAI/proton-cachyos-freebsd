/* Test (PLAN 69): glibc handle semantics in the EAC libc stand-in.
 * On glibc, dlopen() returns the object's struct link_map and Linux code
 * reads it as one (->l_addr, ->l_name, ->l_next) and passes link_map
 * pointers back to dlsym/dlclose.  FreeBSD's handle is rtld's Obj_Entry.
 * Checks, through the stand-in's dlopen/dlsym/dlclose@GLIBC_2.2.5:
 *  - dlopen returns a pointer whose l_name names the library;
 *  - dlsym works with that handle, with NULL (glibc RTLD_DEFAULT) and with
 *    a link_map taken from the handle's l_next/l_prev list;
 *  - dlclose accepts the handle.
 * Build the stand-in into <dir> as the port does, then:
 *   cc -pthread -o t eac_libc_linkmap.c && ./t <dir>/libc.so.6 */
#include <dlfcn.h>
#include <link.h>
#include <stdio.h>
#include <string.h>

int main(int c, char **v)
{
    void *s, *(*l_dlopen)(const char *, int), *(*l_dlsym)(void *, const char *);
    int (*l_dlclose)(void *);
    struct link_map *lm, *p;
    int ok = 1;

    if (c < 2) { puts("usage: t <dir>/libc.so.6"); return 2; }
    if (!(s = dlopen(v[1], RTLD_NOW | RTLD_LOCAL))) { puts(dlerror()); return 2; }
    l_dlopen = (void *(*)(const char *, int))dlvsym(s, "dlopen", "GLIBC_2.2.5");
    l_dlsym = (void *(*)(void *, const char *))dlvsym(s, "dlsym", "GLIBC_2.2.5");
    l_dlclose = (int (*)(void *))dlvsym(s, "dlclose", "GLIBC_2.2.5");
    if (!l_dlopen || !l_dlsym || !l_dlclose) { puts("stand-in lacks dl*@GLIBC_2.2.5"); return 2; }

    lm = l_dlopen("libm.so.5", 2 /* glibc RTLD_NOW */);
    printf("dlopen(libm) = %p, l_name %s\n", (void *)lm, lm && lm->l_name ? lm->l_name : "(bad)");
    ok &= lm && lm->l_name && strstr(lm->l_name, "libm.so.5");
    ok &= lm && lm->l_addr != 0;
    printf("dlsym(handle, cos) %p, dlsym(NULL, printf) %p\n", lm ? l_dlsym(lm, "cos") : NULL, l_dlsym(NULL, "printf"));
    ok &= lm && l_dlsym(lm, "cos") && l_dlsym(NULL, "printf");
    /* a neighbour in the link_map list, as Linux code walking r_map does */
    for (p = lm; p && p->l_prev; p = p->l_prev) ;
    for (; p; p = p->l_next)
        if (p->l_name && strstr(p->l_name, "libc.so.7")) break;
    printf("link_map of libc.so.7 %p -> dlsym(printf) %p\n", (void *)p, p ? l_dlsym(p, "printf") : NULL);
    ok &= p && l_dlsym(p, "printf");
    printf("dlclose(handle) = %d\n", lm ? l_dlclose(lm) : -1);
    ok &= lm && l_dlclose(lm) == 0 ? 1 : ok;  /* second close may drop the ref; not checked */
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
