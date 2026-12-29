/* Test (PLAN 72): Linux ptrace traces threads, FreeBSD traces processes.
 * A child does PTRACE_TRACEME + raise(SIGSTOP) through libeac-netfix.so,
 * then starts a thread that sends itself SIGUSR1, then raises SIGUSR2 on
 * its main (traced) thread.  Linux, without PTRACE_O_TRACECLONE: the new
 * thread is not traced, so its SIGUSR1 goes to the handler with no ptrace
 * stop; the main thread's SIGUSR2 stops it and is reported to the tracer.
 * FreeBSD alone reports both.  Checks that the tracer, through netfix's
 * waitpid@GLIBC_2.2.5, sees only SIGSTOP and SIGUSR2 (Linux numbers 19, 12),
 * and that both handlers ran.
 * Native FreeBSD program:
 *   cc -pthread -o t eac_netfix_threads.c && ./t <path>/libeac-netfix.so */
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t got1, got2;
static void on1(int s) { (void)s; got1 = 1; }
static void on2(int s) { (void)s; got2 = 1; }
static void *thr(void *a) { (void)a; pthread_kill(pthread_self(), SIGUSR1); return NULL; }

int main(int c, char **v)
{
    long (*pt)(int, ...);
    int (*lraise)(int), (*lwaitpid)(int, int *, int);
    void *h;
    pid_t pid;
    int st, ok = 1, stops = 0, saw12 = 0, saw10 = 0;

    if (c < 2) { puts("usage: t <path>/libeac-netfix.so"); return 2; }
    if (!(h = dlopen(v[1], RTLD_NOW | RTLD_GLOBAL))) { puts(dlerror()); return 2; }
    if (!dlopen("/usr/local/lib/libc6-shim/libc6.so", RTLD_NOW | RTLD_GLOBAL)) { puts(dlerror()); return 2; }
    pt = (long (*)(int, ...))dlvsym(h, "ptrace", "GLIBC_2.2.5");
    lraise = (int (*)(int))dlvsym(h, "raise", "GLIBC_2.2.5");
    lwaitpid = (int (*)(int, int *, int))dlvsym(h, "waitpid", "GLIBC_2.2.5");
    if (!pt || !lraise || !lwaitpid) { puts("netfix exports missing"); return 2; }

    if (!(pid = fork()))
    {
        pthread_t t;
        signal(SIGUSR1, on1);
        signal(SIGUSR2, on2);
        pt(0, 0, NULL, NULL);                 /* TRACEME */
        lraise(19);                           /* Linux SIGSTOP */
        pthread_create(&t, NULL, thr, NULL);
        pthread_join(t, NULL);
        lraise(12);                           /* Linux SIGUSR2, main thread */
        _exit(got1 && got2 ? 0 : 3);
    }
    for (;;)
    {
        if (lwaitpid(pid, &st, 0) != pid) { ok = 0; break; }
        if (WIFEXITED(st) || WIFSIGNALED(st)) break;
        if ((st & 0xff) == 0x7f)
        {
            int sig = (st >> 8) & 0xff;       /* Linux number */
            stops++;
            if (sig == 12) saw12 = 1;
            if (sig == 10) saw10 = 1;
            printf("tracer: stop with Linux signal %d\n", sig);
            /* SIGSTOP is swallowed, other signals passed on (CONT with sig) */
            pt(7, pid, NULL, (void *)(long)(sig == 19 ? 0 : sig));
        }
    }
    printf("child %s %d; stops %d; saw SIGUSR2 %d (want 1), saw thread's SIGUSR1 %d (want 0)\n",
           WIFEXITED(st) ? "exit" : "signal", WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st), stops, saw12, saw10);
    ok &= WIFEXITED(st) && WEXITSTATUS(st) == 0 && saw12 && !saw10;
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
