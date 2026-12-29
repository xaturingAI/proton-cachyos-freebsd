/* Test: a traced child whose raw Linux syscalls are blocked by winesud and
 * emulated by a SIGSYS handler (what Wine does in EAC's forked child,
 * PLAN 45) must look to the tracer like plain Linux syscalls:
 *  - PTRACE_SYSCALL stops at the entry of Linux memfd_create (319) with
 *    orig_rax 319, rax -ENOSYS, rdi = the name; the next stop is its exit
 *    with orig_rax 319 and rax = the handler's result (4242), and no
 *    SIGSYS stop is ever reported;
 *  - after PTRACE_CONT there are no more syscall stops (FreeBSD's
 *    PT_SYSCALL stays on until cleared), a later blocked Linux write (1)
 *    is emulated with its SIGSYS stop hidden, and waitpid reports the
 *    child's exit code;
 *  - like EAC's child, it then execs a Linux program: the tracer sees a
 *    Linux exec event (0x4057f with TRACEEXEC), GETEVENTMSG = the pid, and
 *    PTRACE_SYSCALL from there gives the execve exit stop (orig_rax 59)
 *    that FreeBSD does not make (PLAN 46);
 *  - PTRACE_GETSIGINFO at each of those stops gives Linux's siginfo
 *    (SIGSTOP from raise: SI_TKILL; syscall stop 0x85; exec event 0x405),
 *    with si_pid = the child (PLAN 48).
 * Needs /dev/winesud.  The child registers itself after fork, so this tests
 * libeac-netfix.so alone (the fork inheritance is in winesud_test).
 * Native FreeBSD program:
 *   cc -I../../../kmod/winesud -o t eac_netfix_linuxchild.c && ./t <path>/libeac-netfix.so */
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <link.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>
#include "winesud.h"

static volatile char selector = WINESUD_SELECTOR_ALLOW;
static struct winesud_args args;
static const char memfd_name[] = "eac-test";

/* Raw Linux syscall with 3 arguments from this program's own code (not an
 * allowed range), as EAC's module does. */
static __attribute__((noinline)) long raw3(long nr, long a0, long a1, long a2)
{
    long rax = nr;
    register long rdi __asm__("rdi") = a0, rsi __asm__("rsi") = a1, rdx __asm__("rdx") = a2;
    __asm__ volatile("syscall" : "+a"(rax), "+r"(rdi), "+r"(rsi), "+r"(rdx) : : "rcx", "r11", "memory", "cc");
    return rax;
}

/* Wine's linux_syscall_emulate in miniature. */
static void sigsys(int sig, siginfo_t *si, void *ctx)
{
    mcontext_t *m = &((ucontext_t *)ctx)->uc_mcontext;
    (void)sig; (void)si;
    if (m->mc_rax == 319) m->mc_rax = 4242;               /* "fd" */
    else if (m->mc_rax == 1) m->mc_rax = m->mc_rdx;       /* write: all bytes */
    else m->mc_rax = -38;
}

static int add_range(struct dl_phdr_info *info, size_t size, void *data)
{
    int *first = data, i;
    uint64_t lo = UINT64_MAX, hi = 0;
    (void)size;
    if (*first) { *first = 0; return 0; }                 /* not the program itself */
    for (i = 0; i < info->dlpi_phnum; i++)
    {
        const Elf_Phdr *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD || !(ph->p_flags & PF_X)) continue;
        if (info->dlpi_addr + ph->p_vaddr < lo) lo = info->dlpi_addr + ph->p_vaddr;
        if (info->dlpi_addr + ph->p_vaddr + ph->p_memsz > hi) hi = info->dlpi_addr + ph->p_vaddr + ph->p_memsz;
    }
    if (hi > lo && args.nranges < WINESUD_MAX_RANGES)
    {
        args.ranges[args.nranges].start = lo;
        args.ranges[args.nranges].len = hi - lo;
        args.nranges++;
    }
    return 0;
}

/* PTRACE_GETSIGINFO at a stop: want Linux's si_signo/si_code and si_pid
 * = the child (PLAN 48: EAC stopped right after this call at the exec
 * event when it got FreeBSD's answer). */
static long (*gpt)(int, ...);
static int siginfo_is(const char *where, int pid, int signo, int code)
{
    int si[32];
    memset(si, 0xff, sizeof(si));
    if (gpt(0x4202, pid, NULL, si) != 0) { printf("%s: GETSIGINFO failed\n", where); return 0; }
    printf("%s: siginfo signo %d code %#x pid %d (want %d %#x %d)\n", where, si[0], si[2], si[4], signo, code, pid);
    return si[0] == signo && si[2] == code && si[4] == pid;
}

int main(int c, char **v)
{
    void *h = c > 1 ? dlopen(v[1], RTLD_NOW) : NULL;
    long (*pt)(int, ...), (*raw)(long, long, long, long), (*rawwait)(long, long, long, long), r;
    int (*lraise)(int), (*lwaitpid)(int, int *, int);
    unsigned long regs[27];
    struct iovec iov = { regs, sizeof(regs) };
    int pid, st = 0, ok = 1, i, first = 1, fd;

    if (!h) { puts(c > 1 ? dlerror() : "usage: t libeac-netfix.so"); return 1; }
    pt = (long (*)(int, ...))dlvsym(h, "ptrace", "GLIBC_2.2.5");
    lraise = (int (*)(int))dlvsym(h, "raise", "GLIBC_2.2.5");
    lwaitpid = (int (*)(int, int *, int))dlvsym(h, "waitpid", "GLIBC_2.2.5");
    raw = (long (*)(long, long, long, long))dlsym(h, "eac_netfix_ptrace_raw");
    rawwait = (long (*)(long, long, long, long))dlsym(h, "eac_netfix_wait4_raw");
    gpt = pt;
    if (!pt || !lraise || !lwaitpid || !raw || !rawwait) { puts("missing export"); return 1; }
    if ((fd = open("/dev/winesud", O_RDWR)) < 0) { puts("no /dev/winesud"); return 1; }
    dl_iterate_phdr(add_range, &first);
    args.selector = (uint64_t)(uintptr_t)&selector;

    if (!(pid = fork()))
    {
        struct sigaction sa;
        long r1, r2;
        memset(&sa, 0, sizeof(sa));
        sa.sa_sigaction = sigsys;
        sa.sa_flags = SA_SIGINFO;
        sigaction(SIGSYS, &sa, NULL);
        if (pt(0, 0, NULL, NULL) != 0) _exit(2);            /* PTRACE_TRACEME */
        lraise(19);                                         /* Linux SIGSTOP */
        if (ioctl(fd, WINESUD_IOC_ON, &args) != 0) _exit(3);
        selector = WINESUD_SELECTOR_BLOCK;
        r1 = raw3(319, (long)memfd_name, 1, 0);             /* traced step by step */
        r2 = raw3(1, 1, (long)"ok\n", 3);                   /* after CONT */
        selector = WINESUD_SELECTOR_ALLOW;
        getpid(); getppid();                                /* no stops after CONT */
        if (r1 != 4242 || r2 != 3) _exit(8);
        execl("/compat/linux/bin/true", "true", (char *)NULL);   /* a Linux ELF */
        _exit(9);
    }
    ok &= lwaitpid(pid, &st, 2) == pid && st == ((19 << 8) | 0x7f);
    ok &= siginfo_is("raise(SIGSTOP)", pid, 19, -6);       /* tgkill: SI_TKILL */
    ok &= pt(0x4200, pid, NULL, (void *)0x11) == 0;        /* TRACESYSGOOD|TRACEEXEC, as EAC */
    /* Step over the child's own FreeBSD syscalls to the entry of 319. */
    for (i = 0; i < 50; i++)
    {
        ok &= raw(24, pid, 0, 0) == 0;                      /* raw PTRACE_SYSCALL */
        while ((r = rawwait(pid, (long)&st, 1, 0)) == 0) usleep(1000);
        if (r != pid || st != 0x857f) { printf("unexpected status %#x\n", st); ok = 0; break; }
        if (pt(0x4204, pid, (void *)1, &iov) != 0) { ok = 0; break; }
        if (regs[15] == 319) break;
    }
    printf("entry: orig_rax %ld (want 319) rax %ld (want -38) rdi ok %d\n",
           (long)regs[15], (long)regs[10], regs[14] == (unsigned long)memfd_name);
    ok &= regs[15] == 319 && (long)regs[10] == -38 && regs[14] == (unsigned long)memfd_name;
    ok &= siginfo_is("syscall entry", pid, 5, 0x85);
    ok &= raw(24, pid, 0, 0) == 0;
    while ((r = rawwait(pid, (long)&st, 1, 0)) == 0) usleep(1000);
    ok &= pt(0x4204, pid, (void *)1, &iov) == 0;
    printf("exit: status %#x (want 0x857f) orig_rax %ld (want 319) rax %ld (want 4242)\n",
           st, (long)regs[15], (long)regs[10]);
    ok &= r == pid && st == 0x857f && regs[15] == 319 && regs[10] == 4242;
    ok &= pt(7, pid, NULL, NULL) == 0;                      /* PTRACE_CONT */
    ok &= lwaitpid(pid, &st, 0) == pid;
    printf("after CONT: status %#x (want 0x4057f = exec event)\n", st);
    ok &= st == 0x4057f;
    {
        unsigned long msg = 0;
        ok &= pt(0x4201, pid, NULL, &msg) == 0 && msg == (unsigned long)pid;   /* GETEVENTMSG */
        printf("eventmsg ok %d\n", msg == (unsigned long)pid);
    }
    ok &= siginfo_is("exec event", pid, 5, 0x405);
    ok &= raw(24, pid, 0, 0) == 0;                          /* SYSCALL from the exec event */
    ok &= lwaitpid(pid, &st, 0) == pid;
    ok &= pt(0x4204, pid, (void *)1, &iov) == 0;
    printf("execve exit: status %#x (want 0x857f) orig_rax %ld (want 59) rax %ld (want 0)\n",
           st, (long)regs[15], (long)regs[10]);
    ok &= st == 0x857f && regs[15] == 59 && regs[10] == 0;
    ok &= siginfo_is("execve exit", pid, 5, 0x85);
    ok &= raw(24, pid, 0, 0) == 0;                          /* now a Linux process: Linux numbers */
    ok &= lwaitpid(pid, &st, 0) == pid;
    ok &= pt(0x4204, pid, (void *)1, &iov) == 0;
    printf("first Linux syscall of the new program: orig_rax %ld (Linux number, 12 = brk expected)\n", (long)regs[15]);
    ok &= st == 0x857f && regs[15] == 12;
    ok &= pt(7, pid, NULL, NULL) == 0;
    ok &= lwaitpid(pid, &st, 0) == pid;
    printf("end: status %#x (want 0 = exit 0)\n", st);
    ok &= st == 0;
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
