/*
 * Test for procvm.ko (PLAN 82): procvm_readv/procvm_writev with Linux's
 * process_vm_readv/writev semantics.  Needs `sudo kldload procvm`.
 *   cc -o procvm_test procvm_test.c && ./procvm_test
 * Checks:
 *  1. the syscall numbers are found through modfind/modstat;
 *  2. reading a running child's buffer (the child is not stopped: it keeps
 *     counting while we read);
 *  3. writing into the child (it sees the new value);
 *  4. scatter/gather: two remote ranges into three local buffers, in order;
 *  5. a range that crosses into unmapped memory: partial count returned;
 *     fully unmapped: -1 EFAULT;
 *  6. flags != 0: EINVAL; no such pid: ESRCH.
 */
#include <sys/param.h>
#include <sys/module.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* procvm_readv/writev take (pid_t, iovec *, u_long, iovec *, u_long, u_long).
 * syscall() is variadic: pass the counts and flags as unsigned long, or the
 * upper half of their 64-bit registers is undefined and the kernel sees a
 * huge count (EINVAL).  PV() does that for every call below. */
#define PV(nr, pid, l, lc, r, rc, fl) syscall((nr), (pid_t)(pid), (l), (unsigned long)(lc), (r), (unsigned long)(rc), (unsigned long)(fl))

static int nr_of(const char *name)
{
    struct module_stat ms;
    int id = modfind(name);
    if (id == -1) return -1;
    memset(&ms, 0, sizeof(ms));
    ms.version = sizeof(ms);
    return modstat(id, &ms) == 0 ? ms.data.intval : -1;
}

/* shared with the child through fork(): same addresses in both */
static char buf[64] = "hello from the child";
static volatile long counter;
static char *edge;   /* one mapped page followed by an unmapped one */

int main(void)
{
    int rd = nr_of("sys/procvm_readv"), wr = nr_of("sys/procvm_writev"), ok = 1, p[2];
    char out[64], a[5], b[3], c[64];
    struct iovec l, r, lv[3], rv[2];
    long before, after;
    ssize_t n;
    pid_t pid;

    printf("1. procvm_readv = %d, procvm_writev = %d (want numbers, not -1)\n", rd, wr);
    if (rd < 0 || wr < 0) { puts("FAIL (is procvm.ko loaded?)"); return 1; }

    edge = mmap(NULL, 2 * getpagesize(), PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    munmap(edge + getpagesize(), getpagesize());
    memset(edge, 'E', getpagesize());

    pipe(p);
    if (!(pid = fork()))
    {
        close(p[0]);
        write(p[1], "r", 1);                    /* ready */
        for (;;) { counter++; if (!strcmp(buf, "written by the parent")) { counter = -1000000; for (;;) pause(); } }
    }
    close(p[1]);
    read(p[0], out, 1);

    /* 2. read while it runs */
    l.iov_base = &before; l.iov_len = sizeof(before); r.iov_base = (void *)&counter; r.iov_len = sizeof(counter);
    PV(rd, pid, &l, 1, &r, 1, 0);
    usleep(20000);
    l.iov_base = &after;
    PV(rd, pid, &l, 1, &r, 1, 0);
    memset(out, 0, sizeof(out));
    l.iov_base = out; l.iov_len = sizeof(out); r.iov_base = buf; r.iov_len = sizeof(buf);
    n = PV(rd, pid, &l, 1, &r, 1, 0);
    printf("2. read %zd bytes \"%s\"; child counter %ld -> %ld (want 64, the text, a growing counter)\n", n, out, before, after);
    ok &= n == 64 && !strcmp(out, "hello from the child") && after > before;

    /* 3. write */
    strcpy(out, "written by the parent");
    l.iov_base = out; l.iov_len = strlen(out) + 1; r.iov_base = buf; r.iov_len = l.iov_len;
    n = PV(wr, pid, &l, 1, &r, 1, 0);
    usleep(20000);
    l.iov_base = &after; l.iov_len = sizeof(after); r.iov_base = (void *)&counter; r.iov_len = sizeof(after);
    PV(rd, pid, &l, 1, &r, 1, 0);
    printf("3. wrote %zd bytes; child saw it: counter %ld (want 22, a negative counter)\n", n, after);
    ok &= n == 22 && after < 0;

    /* 4. scatter/gather in order: remote "writ" + "ten by" -> a[5] b[3] c */
    memset(a, 0, sizeof(a)); memset(b, 0, sizeof(b)); memset(c, 0, sizeof(c));
    rv[0].iov_base = buf; rv[0].iov_len = 4;            /* "writ" */
    rv[1].iov_base = buf + 4; rv[1].iov_len = 6;        /* "ten by" */
    lv[0].iov_base = a; lv[0].iov_len = 4;
    lv[1].iov_base = b; lv[1].iov_len = 2;
    lv[2].iov_base = c; lv[2].iov_len = 10;
    n = PV(rd, pid, lv, 3, rv, 2, 0);
    printf("4. gather %zd bytes: \"%s\" \"%s\" \"%s\" (want 10: \"writ\" \"te\" \"n by\")\n", n, a, b, c);
    ok &= n == 10 && !strcmp(a, "writ") && !strcmp(b, "te") && !strcmp(c, "n by");

    /* 5. partial and failed */
    l.iov_base = c; l.iov_len = 32; r.iov_base = edge + getpagesize() - 16; r.iov_len = 32;
    n = PV(rd, pid, &l, 1, &r, 1, 0);
    printf("5a. read across the end of a mapping: %zd (want 16)\n", n);
    ok &= n == 16;
    r.iov_base = edge + getpagesize(); errno = 0;
    n = PV(rd, pid, &l, 1, &r, 1, 0);
    printf("5b. read of unmapped memory: %zd errno %d (want -1, EFAULT %d)\n", n, errno, EFAULT);
    ok &= n == -1 && errno == EFAULT;

    /* 6. argument errors */
    r.iov_base = buf; r.iov_len = 4; errno = 0;
    n = PV(rd, pid, &l, 1, &r, 1, 1);
    printf("6a. flags 1: %zd errno %d (want -1, EINVAL %d)\n", n, errno, EINVAL);
    ok &= n == -1 && errno == EINVAL;
    errno = 0;
    n = PV(rd, 99999, &l, 1, &r, 1, 0);
    printf("6b. no such pid: %zd errno %d (want -1, ESRCH %d)\n", n, errno, ESRCH);
    ok &= n == -1 && errno == ESRCH;

    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
