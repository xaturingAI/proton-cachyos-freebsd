/* Test: libeac-netfix.so ptrace@GLIBC_2.2.5 with Linux request numbers (PLAN 40).
 * Native FreeBSD program: cc -o t eac_netfix_ptrace.c && ./t <path>/libeac-netfix.so
 * Attaches to a child, PEEKs and POKEs a full 8-byte word, detaches, kills. */
#include <sys/wait.h>
#include <dlfcn.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static volatile unsigned long target = 0x1122334455667788UL;

int main(int c, char **v)
{
    void *h = dlopen(v[1], RTLD_NOW);
    long (*pt)(int, ...);
    pid_t pid;
    int st, ok = 1;
    long w;

    if (!h || !(pt = (long (*)(int, ...))dlvsym(h, "ptrace", "GLIBC_2.2.5"))) { puts("no ptrace@GLIBC_2.2.5"); return 1; }
    if (!(pid = fork())) { for (;;) pause(); }
    ok &= pt(16, pid, NULL, NULL) == 0;                       /* PTRACE_ATTACH */
    ok &= waitpid(pid, &st, 0) == pid && WIFSTOPPED(st);
    errno = 1;
    w = pt(2, pid, (void *)&target, NULL);                    /* PTRACE_PEEKDATA */
    ok &= w == 0x1122334455667788L && errno == 0;
    ok &= pt(5, pid, (void *)&target, (void *)0x0102030405060708L) == 0;   /* POKEDATA */
    ok &= pt(2, pid, (void *)&target, NULL) == 0x0102030405060708L;
    ok &= pt(0x4200, pid, NULL, NULL) == 0;                   /* SETOPTIONS: accepted */
    ok &= pt(0x4206, pid, NULL, NULL) == -1 && errno == EIO;  /* SEIZE: EIO, no abort */
    ok &= pt(17, pid, NULL, NULL) == 0;                       /* PTRACE_DETACH */
    kill(pid, SIGKILL); waitpid(pid, &st, 0);
    ok &= WIFSIGNALED(st);
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
