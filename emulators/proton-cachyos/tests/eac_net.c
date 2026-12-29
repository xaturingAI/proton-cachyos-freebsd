/* Test (PLAN 86): socket calls of EAC's module through libeac-netfix.so
 * (setsockopt/getsockopt@GLIBC_2.2.5) and the stand-in (connect,
 * getaddrinfo@GLIBC_2.2.5), Linux numbers in, Linux results out.
 * Before: libc6-shim aborted the process on IP/TCP options it does not
 * know, sent IPv6 options to the IPv4 level, SO_ERROR came back as a
 * FreeBSD errno value, and the stand-in turned network errnos into EINVAL.
 *  1. SOL_TCP: TCP_NODELAY set/get; TCP_CORK, TCP_KEEPIDLE/INTVL/CNT map;
 *     TCP_USER_TIMEOUT / TCP_QUICKACK accepted; TCP_CONGESTION (13, not
 *     mapped): -1 ENOPROTOOPT (92), no abort;
 *  2. SOL_IPV6 IPV6_V6ONLY on an AF_INET6 socket: set 0, get 0, set 1, get 1;
 *  3. SOL_IP IP_TTL set 33 / get 33; IP_RECVERR accepted;
 *  4. a pending ECONNREFUSED (connected UDP socket sent to a closed port):
 *     getsockopt(SO_ERROR) = 111 (Linux ECONNREFUSED; FreeBSD's is 61);
 *  5. blocking connect through the stand-in to a closed port: -1 errno 111;
 *  6. getaddrinfo("localhost", "80") through the stand-in = 0.
 *  7. (PLAN 135) TCP_INFO on a connected loopback socket: 248 bytes,
 *     Linux state 1 (ESTABLISHED), cwnd in segments; IP_MTU_DISCOVER
 *     DO/INTERFACE/out-of-range; SO_PRIORITY 6 ok, 7 EPERM (non-root).
 * Build and run:
 *   cc -o eac_net eac_net.c
 *   c6-shim-env ./eac_net <dir>/eac-glibc   (holds libc.so.6, libeac-netfix.so) */
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int ok = 1;
static void check(const char *what, int cond, const char *got)
{
    printf("%-60s %s (%s)\n", what, cond ? "ok" : "FAIL", got);
    ok &= cond;
}

int main(int argc, char **argv)
{
    int (*sso)(int, int, int, const void *, unsigned int);
    int (*gso)(int, int, int, void *, unsigned int *);
    int (*lconnect)(int, const void *, unsigned int);
    int (*lgai)(const char *, const char *, const void *, void **);
    char p[512], b[256];
    void *nf, *sl, *res = NULL;
    unsigned int l;
    int s, s6, v, r, e, port;
    struct sockaddr_in sin;
    struct pollfd pfd;

    if (argc < 2) { puts("usage: c6-shim-env eac_net <dir with libc.so.6 and libeac-netfix.so>"); return 2; }
    if (!dlopen("/usr/local/lib/libc6-shim/libc6.so", RTLD_NOW | RTLD_GLOBAL)) { puts(dlerror()); return 2; }
    snprintf(p, sizeof(p), "%s/libeac-netfix.so", argv[1]);
    if (!(nf = dlopen(p, RTLD_NOW | RTLD_LOCAL))) { puts(dlerror()); return 2; }
    snprintf(p, sizeof(p), "%s/libc.so.6", argv[1]);
    if (!(sl = dlopen(p, RTLD_NOW | RTLD_LOCAL))) { puts(dlerror()); return 2; }
    sso = (int (*)(int, int, int, const void *, unsigned int))dlvsym(nf, "setsockopt", "GLIBC_2.2.5");
    gso = (int (*)(int, int, int, void *, unsigned int *))dlvsym(nf, "getsockopt", "GLIBC_2.2.5");
    lconnect = (int (*)(int, const void *, unsigned int))dlvsym(sl, "connect", "GLIBC_2.2.5");
    lgai = (int (*)(const char *, const char *, const void *, void **))dlvsym(sl, "getaddrinfo", "GLIBC_2.2.5");
    if (!sso || !gso || !lconnect || !lgai) { puts("exports missing"); return 2; }

    /* 1 */
    s = socket(AF_INET, SOCK_STREAM, 0);
    v = 1; r = sso(s, 6, 1, &v, 4); v = 0; l = 4; gso(s, 6, 1, &v, &l);
    snprintf(b, sizeof(b), "set %d, get %d", r, v);
    check("1a. TCP_NODELAY (6/1) set/get", r == 0 && v != 0, b);
    v = 1; r = sso(s, 6, 3, &v, 4);
    snprintf(b, sizeof(b), "%d", r); check("1b. TCP_CORK (6/3) -> TCP_NOPUSH", r == 0, b);
    v = 30; r = sso(s, 6, 4, &v, 4); v = 0; l = 4; gso(s, 6, 4, &v, &l);
    snprintf(b, sizeof(b), "set %d, get %d", r, v); check("1c. TCP_KEEPIDLE (6/4) set 30 get 30", r == 0 && v == 30, b);
    v = 5; r = sso(s, 6, 6, &v, 4);
    snprintf(b, sizeof(b), "%d", r); check("1d. TCP_KEEPCNT (6/6)", r == 0, b);
    v = 10000; r = sso(s, 6, 18, &v, 4);
    snprintf(b, sizeof(b), "%d", r); check("1e. TCP_USER_TIMEOUT (6/18) accepted", r == 0, b);
    v = 1; r = sso(s, 6, 12, &v, 4);
    snprintf(b, sizeof(b), "%d", r); check("1f. TCP_QUICKACK (6/12) accepted", r == 0, b);
    errno = 0; r = sso(s, 6, 13, "cubic", 5); e = errno;
    snprintf(b, sizeof(b), "%d errno %d", r, e); check("1g. TCP_CONGESTION (6/13): -1, Linux ENOPROTOOPT 92, no abort", r == -1 && e == 92, b);
    close(s);

    /* 2 */
    s6 = socket(AF_INET6, SOCK_STREAM, 0);
    v = 0; r = sso(s6, 41, 26, &v, 4); v = 7; l = 4; gso(s6, 41, 26, &v, &l);
    snprintf(b, sizeof(b), "set %d, get %d", r, v); check("2a. IPV6_V6ONLY (41/26) set 0 get 0", r == 0 && v == 0, b);
    v = 1; r = sso(s6, 41, 26, &v, 4); v = 7; l = 4; gso(s6, 41, 26, &v, &l);
    snprintf(b, sizeof(b), "set %d, get %d", r, v); check("2b. IPV6_V6ONLY set 1 get 1 (shim used the IPv4 level)", r == 0 && v == 1, b);
    close(s6);

    /* 3 */
    s = socket(AF_INET, SOCK_DGRAM, 0);
    v = 33; r = sso(s, 0, 2, &v, 4); v = 0; l = 4; gso(s, 0, 2, &v, &l);
    snprintf(b, sizeof(b), "set %d, get %d", r, v); check("3a. IP_TTL (0/2) set 33 get 33", r == 0 && v == 33, b);
    v = 1; r = sso(s, 0, 11, &v, 4);
    snprintf(b, sizeof(b), "%d", r); check("3b. IP_RECVERR (0/11) accepted", r == 0, b);
    close(s);

    /* a closed local port: bind, read the port, close */
    s = socket(AF_INET, SOCK_STREAM, 0);
    memset(&sin, 0, sizeof(sin));
    sin.sin_len = sizeof(sin); sin.sin_family = AF_INET; sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(s, (struct sockaddr *)&sin, sizeof(sin));
    l = sizeof(sin); getsockname(s, (struct sockaddr *)&sin, (socklen_t *)&l);
    port = ntohs(sin.sin_port);
    close(s);

    /* 4: a pending socket error.  A refused TCP connect to localhost often
     * fails inside connect() itself on FreeBSD (the error is consumed, then
     * SO_ERROR reads 0), so use a connected UDP socket sending to the
     * closed port: the ICMP port-unreachable leaves ECONNREFUSED pending. */
    s = socket(AF_INET, SOCK_DGRAM, 0);
    connect(s, (struct sockaddr *)&sin, sizeof(sin));
    send(s, "x", 1, 0);
    usleep(100000);
    v = -1; l = 4; r = gso(s, 1, 4, &v, &l);
    snprintf(b, sizeof(b), "%d, value %d (FreeBSD ECONNREFUSED is %d)", r, v, ECONNREFUSED);
    check("4.  SO_ERROR pending ECONNREFUSED reads as Linux 111", r == 0 && v == 111, b);
    close(s);

    /* 5: the stand-in's connect with a Linux sockaddr (family u16 first) */
    {
        unsigned char lsa[16] = { 2, 0, (unsigned char)(port >> 8), (unsigned char)port, 127, 0, 0, 1 };
        s = socket(AF_INET, SOCK_STREAM, 0);
        errno = 0; r = lconnect(s, lsa, 16); e = errno;
        snprintf(b, sizeof(b), "%d errno %d", r, e);
        check("5.  blocking connect to a closed port: -1 errno 111", r == -1 && e == 111, b);
        close(s);
    }

    /* 6 */
    r = lgai("localhost", "80", NULL, &res);
    snprintf(b, sizeof(b), "%d", r); check("6.  getaddrinfo(localhost, 80) through the stand-in", r == 0, b);

    /* 7 (PLAN 135) */
    {
        unsigned char ti[512];
        unsigned int cwnd = 0;
        int srv, cli, acc;

        srv = socket(AF_INET, SOCK_STREAM, 0);
        memset(&sin, 0, sizeof(sin));
        sin.sin_len = sizeof(sin); sin.sin_family = AF_INET; sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(srv, (struct sockaddr *)&sin, sizeof(sin)); listen(srv, 1);
        l = sizeof(sin); getsockname(srv, (struct sockaddr *)&sin, (socklen_t *)&l);
        cli = socket(AF_INET, SOCK_STREAM, 0);
        connect(cli, (struct sockaddr *)&sin, sizeof(sin));
        acc = accept(srv, NULL, NULL);
        l = sizeof(ti); memset(ti, 0xff, sizeof(ti)); r = gso(cli, 6, 11, ti, &l);
        if (l >= 84) memcpy(&cwnd, ti + 80, 4);
        snprintf(b, sizeof(b), "%d, len %u, state %d, cwnd %u", r, l, ti[0], cwnd);
        check("7a. TCP_INFO (6/11): 248 bytes, state 1, cwnd in segments", r == 0 && l == 248 && ti[0] == 1 && cwnd >= 1 && cwnd < 1000, b);
        close(acc); close(cli); close(srv);

        s = socket(AF_INET, SOCK_DGRAM, 0);
        v = 4; r = sso(s, 0, 10, &v, 4); v = 7; l = 4; gso(s, 0, 10, &v, &l);
        snprintf(b, sizeof(b), "set %d, get %d", r, v);
        check("7b. IP_MTU_DISCOVER INTERFACE (4): no DF, reads WANT (1)", r == 0 && v == 1, b);
        v = 2; sso(s, 0, 10, &v, 4); v = 7; l = 4; gso(s, 0, 10, &v, &l);
        snprintf(b, sizeof(b), "get %d", v); check("7c. IP_MTU_DISCOVER DO (2): reads DO (2)", v == 2, b);
        v = 9; errno = 0; r = sso(s, 0, 10, &v, 4); e = errno;
        snprintf(b, sizeof(b), "%d errno %d", r, e); check("7d. IP_MTU_DISCOVER 9: Linux EINVAL (22)", r == -1 && e == 22, b);
        v = 6; r = sso(s, 1, 12, &v, 4);
        snprintf(b, sizeof(b), "%d", r); check("7e. SO_PRIORITY 6 accepted", r == 0, b);
        v = 7; errno = 0; r = sso(s, 1, 12, &v, 4); e = errno;
        snprintf(b, sizeof(b), "%d errno %d (euid %d)", r, e, (int)geteuid());
        check("7f. SO_PRIORITY 7: Linux EPERM (1) unless root", geteuid() == 0 ? r == 0 : (r == -1 && e == 1), b);
        close(s);
    }

    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
