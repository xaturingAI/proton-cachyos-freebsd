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
    /* Is `self` (an address in this library) inside this object? */
    for (i = 0; i < info->dlpi_phnum; i++)
    {
        ph = &info->dlpi_phdr[i];
        if (ph->p_type == PT_LOAD && (uintptr_t)self >= info->dlpi_addr + ph->p_vaddr &&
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
    return 1;                                           /* done: stop iterating */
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

EXPORT void eac_set_hooks(const struct eac_hooks *h)
{
    hooks = *h;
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

EXPORT void *eac_dlopen(const char *path, int mode) __asm__("dlopen");
EXPORT void *eac_dlopen(const char *path, int mode)
{
    int fd = proc_fd(path);
    struct link_map *lm;
    void *h;

    if (hooks.loading) hooks.loading(1);
    /* fdlopen() maps the object from an open fd: what Linux's dlopen of
     * /proc/self/fd/N amounts to.  It does not need fdescfs. */
    if (fd >= 0) h = fdlopen(fd, bsd_mode(mode));
    else h = real_dlopen(path, bsd_mode(mode));
    if (hooks.loading) hooks.loading(0);

    if (h && hooks.add_range && dlinfo(h, RTLD_DI_LINKMAP, &lm) == 0)
        dl_iterate_phdr(add_ranges_cb, (void *)lm->l_addr);
    return h;
}

EXPORT void *eac_dlsym(void *handle, const char *name) __asm__("dlsym");
EXPORT void *eac_dlsym(void *handle, const char *name)
{
    return real_dlsym(bsd_handle(handle), name);
}

EXPORT char *eac_dlerror(void) __asm__("dlerror");
EXPORT char *eac_dlerror(void)
{
    return real_dlerror();
}

EXPORT int eac_dlclose(void *handle) __asm__("dlclose");
EXPORT int eac_dlclose(void *handle)
{
    return real_dlclose(handle);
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
