/* Test: EAC's anti-debug handshake through libeac-netfix.so, Linux numbers only
 * (PLAN 41).  Child: ptrace(PTRACE_TRACEME) + raise(SIGSTOP=19).  Parent:
 * waitpid must report a Linux stop status (19 << 8 | 0x7f), PEEKDATA works,
 * then SETOPTIONS(TRACESYSGOOD) + raw PTRACE_SYSCALL (eac_netfix_ptrace_raw,
 * what ntdll's syscall 101 calls) must stop at the child's getpid() with
 * status 0x857f, and GETREGS must show orig_rax = Linux getpid (39), rax =
 * -ENOSYS (PLAN 42, 44); GETREGSET(NT_PRSTATUS) the same, with iov_len cut to
 * 216 and NT_PRFPREG 512 bytes (PLAN 44); the syscall stop is collected with a raw wait4(WNOHANG) poll,
 * as EAC does (eac_netfix_wait4_raw, ntdll's syscall 61, PLAN 43);
 * kill(child, 9) then waitpid reports Linux "killed by 9".
 * Native FreeBSD program: cc -o t eac_netfix_traceme.c && ./t <path>/libeac-netfix.so */
#include <sys/syscall.h>
#include <sys/uio.h>
#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>

static volatile long marker = 0x5eed;

int main(int c, char **v)
{
    void *h = dlopen(v[1], RTLD_NOW);
    long (*pt)(int, ...);
    int (*lraise)(int), (*lkill)(int, int), (*lwaitpid)(int, int *, int);
    long (*raw)(long, long, long, long), (*rawwait)(long, long, long, long), r;
    unsigned long regs[27];
    int pid, st = 0, ok = 1;

    if (!h) { puts(dlerror()); return 1; }
    pt = (long (*)(int, ...))dlvsym(h, "ptrace", "GLIBC_2.2.5");
    lraise = (int (*)(int))dlvsym(h, "raise", "GLIBC_2.2.5");
    lkill = (int (*)(int, int))dlvsym(h, "kill", "GLIBC_2.2.5");
    lwaitpid = (int (*)(int, int *, int))dlvsym(h, "waitpid", "GLIBC_2.2.5");
    raw = (long (*)(long, long, long, long))dlsym(h, "eac_netfix_ptrace_raw");
    rawwait = (long (*)(long, long, long, long))dlsym(h, "eac_netfix_wait4_raw");
    if (!pt || !lraise || !lkill || !lwaitpid || !raw || !rawwait) { puts("missing export"); return 1; }

    if (!(pid = fork()))
    {
        if (pt(0, 0, NULL, NULL) != 0) _exit(2);          /* PTRACE_TRACEME */
        lraise(19);                                         /* Linux SIGSTOP */
        syscall(SYS_getpid);                                /* the parent traces this one */
        _exit(3);                                           /* not reached before kill */
    }
    ok &= lwaitpid(pid, &st, 2) == pid;                     /* WUNTRACED */
    printf("stop status %#x (want 0x137f)\n", st);
    ok &= st == ((19 << 8) | 0x7f);
    ok &= pt(2, pid, (void *)&marker, NULL) == 0x5eed;      /* PEEKDATA from the stopped child */
    ok &= pt(0x4200, pid, NULL, (void *)0x11) == 0;        /* SETOPTIONS TRACESYSGOOD|TRACEEXIT */
    ok &= raw(24, pid, 0, 0) == 0;                          /* raw PTRACE_SYSCALL */
    while ((r = rawwait(pid, (long)&st, 1, 0)) == 0) usleep(1000);   /* raw wait4, Linux WNOHANG */
    ok &= r == pid;
    printf("syscall stop status %#x (want 0x857f)\n", st);
    ok &= st == 0x857f;
    ok &= pt(12, pid, NULL, regs) == 0;                     /* GETREGS: orig_rax = [15], rax = [10] */
    printf("orig_rax %ld (want 39) rax %ld (want -38)\n", (long)regs[15], (long)regs[10]);
    ok &= regs[15] == 39 && (long)regs[10] == -38;
    {
        unsigned long rs[40] = { 0 };
        unsigned char fp[600];
        struct iovec iov = { rs, sizeof(rs) };
        ok &= pt(0x4204, pid, (void *)1, &iov) == 0;        /* GETREGSET NT_PRSTATUS */
        printf("regset len %zu (want 216) orig_rax %lu\n", iov.iov_len, rs[15]);
        ok &= iov.iov_len == 216 && rs[15] == 39 && rs[16] == regs[16];
        iov.iov_base = fp; iov.iov_len = sizeof(fp);
        ok &= pt(0x4204, pid, (void *)2, &iov) == 0;        /* NT_PRFPREG */
        ok &= iov.iov_len == 512;
        ok &= pt(0x4204, pid, (void *)0x202, &iov) == -1;   /* XSTATE: error, not abort */
    }
    ok &= lkill(pid, 9) == 0;
    ok &= lwaitpid(pid, &st, 0) == pid;
    printf("kill status %#x (want 0x9)\n", st);
    ok &= (st & 0x7f) == 9;
    ok &= rawwait(pid, (long)&st, 1, 0) == -10;            /* reaped: -ECHILD, raw convention */
    ok &= lraise(-5) == -1;                                 /* bad signal: error, not abort */
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
