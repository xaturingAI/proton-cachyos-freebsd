/* Test (PLAN 85): /proc/self/maps for EAC's module, as the stand-in serves it
 * (Linux open, syscall 2, through the stand-in's glibc syscall()).  Before:
 * the stand-in passed it to linprocfs (device always 00:00, 16-digit
 * addresses, FreeBSD's libc.so.7 under its own name, anonymous memory with
 * an offset, no [stack], memfd objects without a name).  Checks:
 *  1. every line parses as Linux "start-end perms offset maj:min inode [name]",
 *     names start in column 73;
 *  2. a mapped file: maj:min = glibc major()/minor() of its stat() st_dev,
 *     inode = st_ino, offset as mapped; MAP_SHARED shows 's', MAP_PRIVATE 'p';
 *  3. an anonymous mapping: offset 0, 00:00 0, no name;
 *  4. the main thread stack is "[stack]";
 *  5. no path contains "libc" except the stand-in (".../eac-glibc/libc.so.6");
 *  6. a module loaded by the stand-in's dlopen from a memfd (as EAC's is):
 *     "/memfd:<name> (deleted)" with the memfd's device/inode;
 *  7. readlink of the maps fd: "/proc/<pid>/maps".
 * Build and run:
 *   cc -O2 -fPIC -shared -o mod.so eac_child_mode.c -DMODULE   (any small .so)
 *   cc -o eac_proc_maps eac_proc_maps.c
 *   c6-shim-env ./eac_proc_maps <dir>/eac-glibc/libc.so.6 mod.so */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int ok = 1;
static void check(const char *what, int cond, const char *got)
{
    printf("%-58s %s (%s)\n", what, cond ? "ok" : "FAIL", got);
    ok &= cond;
}
static unsigned gmajor(unsigned long long d) { return (unsigned)(((d >> 8) & 0xfff) | ((unsigned)(d >> 32) & ~0xfffu)); }
static unsigned gminor(unsigned long long d) { return (unsigned)((d & 0xff) | ((unsigned)(d >> 12) & ~0xffu)); }

static char *text;
/* the line whose range holds addr */
static const char *line_of(const void *addr, char *out, size_t size)
{
    char *l = text, *e;
    unsigned long a, b;
    while (*l)
    {
        e = strchr(l, '\n');
        if (sscanf(l, "%lx-%lx", &a, &b) == 2 && (unsigned long)addr >= a && (unsigned long)addr < b)
        {
            size_t n = e ? (size_t)(e - l) : strlen(l);
            if (n >= size) n = size - 1;
            memcpy(out, l, n); out[n] = 0;
            return out;
        }
        if (!e) break;
        l = e + 1;
    }
    snprintf(out, size, "(no line)");
    return NULL;
}

int main(int argc, char **argv)
{
    long (*sc)(long, ...);
    int (*mfc)(const char *, unsigned int);
    void *(*ldlopen)(const char *, int);
    ssize_t (*rl)(const char *, char *, size_t);
    const char *file = "/usr/local/proton-cachyos/proton";
    char l[1024], want[256], b[256], perms[8], name[512];
    unsigned long a, e, off, ino;
    unsigned maj, mnr;
    struct stat st;
    void *h, *fsh, *fpr, *anon, *mod;
    int fd, mfd, mapsfd, lines = 0, bad = 0, col = 0, libc_seen = 0, n;
    long r;
    size_t used = 0, cap = 1 << 22;
    FILE *f;

    if (argc < 3) { puts("usage: c6-shim-env eac_proc_maps <eac-glibc/libc.so.6> <a .so>"); return 2; }
    if (!dlopen("/usr/local/lib/libc6-shim/libc6.so", RTLD_NOW | RTLD_GLOBAL)) { puts(dlerror()); return 2; }
    if (!(h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL))) { puts(dlerror()); return 2; }
    sc = (long (*)(long, ...))dlvsym(h, "syscall", "GLIBC_2.2.5");
    mfc = (int (*)(const char *, unsigned int))dlvsym(h, "memfd_create", "GLIBC_2.27");
    ldlopen = (void *(*)(const char *, int))dlvsym(h, "dlopen", "GLIBC_2.2.5");
    rl = (ssize_t (*)(const char *, char *, size_t))dlvsym(h, "readlink", "GLIBC_2.2.5");
    if (!sc || !mfc || !ldlopen || !rl) { puts("stand-in exports missing"); return 2; }

    /* 6: a module from a memfd, loaded by the stand-in's dlopen like EAC's */
    {
        int src = open(argv[2], O_RDONLY);
        char buf[65536], path[64];
        ssize_t k;
        mfd = mfc("eac-test-module", 0);
        while ((k = read(src, buf, sizeof(buf))) > 0) write(mfd, buf, k);
        close(src);
        snprintf(path, sizeof(path), "/proc/self/fd/%d", mfd);
        mod = ldlopen(path, 2 /* RTLD_NOW */);
        if (!mod) printf("note: stand-in dlopen of the memfd failed\n");
    }
    fd = open(file, O_RDONLY);
    fstat(fd, &st);
    fsh = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
    fpr = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
    anon = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    memset(anon, 1, 3 * 4096);

    mapsfd = (int)sc(2L, "/proc/self/maps", 0L, 0L);     /* Linux open */
    if (mapsfd < 0) { printf("open /proc/self/maps failed: %d\n", mapsfd); return 1; }
    text = malloc(cap);
    while ((r = read(mapsfd, text + used, cap - used - 1)) > 0) used += r;
    text[used] = 0;

    /* 1 + 5 */
    for (char *p = text; *p; )
    {
        char *q = strchr(p, '\n');
        if (q) *q = 0;
        name[0] = 0;
        n = sscanf(p, "%lx-%lx %7s %lx %x:%x %lu %511[^\n]", &a, &e, perms, &off, &maj, &mnr, &ino, name);
        lines++;
        if (n < 7 || strlen(perms) != 4 || a >= e) { if (bad++ < 3) printf("  bad line: %s\n", p); }
        if (n == 8 && strlen(p) > 73 && p[72] != ' ' ) col++;
        if (n == 8 && strlen(p) > 73 && p[73] == ' ') col++;
        if (strstr(name, "libc") && !strstr(name, "/eac-glibc/")) { if (libc_seen++ < 2) printf("  libc path: %s\n", name); }
        if (q) { *q = '\n'; p = q + 1; } else break;
    }
    snprintf(b, sizeof(b), "%d lines, %d bad, %d misaligned names", lines, bad, col);
    check("1.  Linux line format, names in column 73", lines > 20 && !bad && !col, b);

    /* 2 */
    snprintf(want, sizeof(want), "%02x:%02x %lu", gmajor(st.st_dev), gminor(st.st_dev), (unsigned long)st.st_ino);
    line_of(fsh, l, sizeof(l));
    check("2a. shared file mapping: 's', device:inode = stat()", strstr(l, " r--s ") && strstr(l, want) && strstr(l, "/proton"), l);
    line_of(fpr, l, sizeof(l));
    check("2b. private file mapping: 'p', device:inode = stat()", strstr(l, " r--p ") && strstr(l, want), l);

    /* 3 */
    line_of(anon, l, sizeof(l));
    check("3.  anonymous: offset 0, 00:00 0, no name", sscanf(l, "%lx-%lx %7s %lx %x:%x %lu %511s", &a, &e, perms, &off, &maj, &mnr, &ino, name) == 7
          && off == 0 && maj == 0 && mnr == 0 && ino == 0, l);

    /* 4 */
    line_of(&fd, l, sizeof(l));
    check("4.  main thread stack: [stack]", strstr(l, "[stack]") != NULL, l);

    /* 5 */
    snprintf(b, sizeof(b), "%d libc paths", libc_seen);
    check("5.  only the stand-in looks like libc", !libc_seen && strstr(text, "/eac-glibc/libc.so.6"), b);

    /* 6 */
    {
        void *fn = mod ? dlsym(RTLD_DEFAULT, "nonexistent_symbol_xyz") : NULL;
        struct stat ms;
        Dl_info di;
        (void)fn;
        fstat(mfd, &ms);
        snprintf(want, sizeof(want), "%02x:%02x %lu", gmajor(ms.st_dev), gminor(ms.st_dev), (unsigned long)ms.st_ino);
        /* any address inside the module: its link_map l_addr is the base */
        l[0] = 0;
        if (mod) line_of(*(void **)mod, l, sizeof(l));   /* struct link_map: l_addr first */
        (void)di;
        check("6.  memfd module: /memfd:eac-test-module (deleted), its dev:inode",
              strstr(l, "/memfd:eac-test-module (deleted)") && strstr(l, want), l);
    }

    /* 8 (PLAN 87): an unnamed memfd ntdll mapped from wineserver, noted
     * through eac_note_shm: readlink and maps say /memfd:wine-mapping */
    {
        void (*note)(int, const char *, void *, size_t) =
            (void (*)(int, const char *, void *, size_t))dlsym(h, "eac_note_shm");
        int sfd = memfd_create("", 0);        /* FreeBSD's own: no name noted */
        void *sm;
        char pth[64];
        ftruncate(sfd, 65536);
        sm = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
        if (note) note(sfd, "wine-mapping", sm, 65536);
        close(mapsfd);
        mapsfd = (int)sc(2L, "/proc/self/maps", 0L, 0L);
        used = 0;
        while ((r = read(mapsfd, text + used, cap - used - 1)) > 0) used += r;
        text[used] = 0;
        line_of(sm, l, sizeof(l));
        check("8a. noted shm range: /memfd:wine-mapping (deleted), 's'", note && strstr(l, "/memfd:wine-mapping (deleted)") && strstr(l, "rw-s"), l);
        snprintf(pth, sizeof(pth), "/proc/self/fd/%d", sfd);
        n = (int)rl(pth, b, sizeof(b) - 1); b[n > 0 ? n : 0] = 0;
        check("8b. readlink of that fd: /memfd:wine-mapping (deleted)", !strcmp(b, "/memfd:wine-mapping (deleted)"), b);
    }

    /* 7 */
    snprintf(want, sizeof(want), "/proc/self/fd/%d", mapsfd);
    n = (int)rl(want, b, sizeof(b) - 1); b[n > 0 ? n : 0] = 0;
    snprintf(want, sizeof(want), "/proc/%d/maps", (int)getpid());
    check("7.  readlink of the maps fd", !strcmp(b, want), b);

    if (argc > 3 && (f = fopen(argv[3], "w"))) { fputs(text, f); fclose(f); }   /* optional copy */
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
