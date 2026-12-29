/*
 * eac-netfix.c: setsockopt/getsockopt for Linux code running in a native
 * FreeBSD Wine process, filling a gap in libc6-shim.
 *
 * Installed as <ntdll.so dir>/eac-glibc/libeac-netfix.so and loaded with
 * RTLD_GLOBAL by Wine's ntdll (eac_libc_load in signal_x86_64.c) when
 * WINE_HACK_NATIVE_SYSCALLS=1, i.e. for Easy Anti-Cheat.
 *
 * Why: EAC's Linux module calls setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO=20,
 * ...).  libc6-shim's setsockopt has no mapping for Linux SO_RCVTIMEO and
 * calls abort() ("linux_to_native_so_opt: Unknown linux so option: 20"),
 * which killed the EAC bootstrapper ("Launch Error: 256").
 *
 * How it stays out of FreeBSD code: both functions are defined only under
 * the symbol version GLIBC_2.2.5 (eac-netfix.map).  Linux objects ask for
 * setsockopt@GLIBC_2.2.5; FreeBSD objects ask for setsockopt@FBSD_1.0 and
 * never bind here.  Being RTLD_GLOBAL and loaded before EAC's module, we
 * are found before libc6-shim's definition of the same version.
 *
 * SOL_SOCKET options are translated here and passed straight to FreeBSD
 * (none of them need struct conversion on amd64: int, struct linger and
 * struct timeval have the same layout).  Other levels (IPPROTO_TCP, ...)
 * go on to libc6-shim's own setsockopt/getsockopt.
 */
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/sysctl.h>
#include <dlfcn.h>
#include <errno.h>
#include <stddef.h>
#include <unistd.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <netinet/tcp_fsm.h>   /* PLAN 135: TCPS_* for TCP_INFO */
#include <stdint.h>
#include <string.h>
#include <stdio.h>

#define EXPORT __attribute__((visibility("default")))

/* Export eac_* as setsockopt/getsockopt with version GLIBC_2.2.5 only. */
__asm__(".symver eac_setsockopt,setsockopt@@GLIBC_2.2.5");
__asm__(".symver eac_getsockopt,getsockopt@@GLIBC_2.2.5");

#define LINUX_SOL_SOCKET 1

/* Linux SOL_SOCKET option -> FreeBSD option; 0 = accept and ignore
 * (Linux-only tuning with no FreeBSD meaning); -1 = unknown. */
static int bsd_so_opt(int linux_opt)
{
    switch (linux_opt)
    {
    case 1:  return SO_DEBUG;
    case 2:  return SO_REUSEADDR;
    case 3:  return SO_TYPE;
    case 4:  return SO_ERROR;
    case 5:  return SO_DONTROUTE;
    case 6:  return SO_BROADCAST;
    case 7:  return SO_SNDBUF;
    case 8:  return SO_RCVBUF;
    case 9:  return SO_KEEPALIVE;
    case 10: return SO_OOBINLINE;
    case 13: return SO_LINGER;
    case 15: return SO_REUSEPORT;
    case 18: return SO_RCVLOWAT;
    case 19: return SO_SNDLOWAT;
    case 20: return SO_RCVTIMEO;      /* SO_RCVTIMEO_OLD: struct timeval */
    case 21: return SO_SNDTIMEO;      /* SO_SNDTIMEO_OLD */
    case 29: return SO_TIMESTAMP;
    case 30: return SO_ACCEPTCONN;
    case 32: return SO_SNDBUF;        /* SO_SNDBUFFORCE (needs CAP_NET_ADMIN on Linux) */
    case 33: return SO_RCVBUF;        /* SO_RCVBUFFORCE */
    case 38: return SO_PROTOCOL;
    case 39: return SO_DOMAIN;
    case 11:                          /* SO_NO_CHECK */
    case 12:                          /* SO_PRIORITY */
    case 16:                          /* SO_PASSCRED */
    case 36:                          /* SO_MARK */
    case 46:                          /* SO_BUSY_POLL */
    case 47:                          /* SO_MAX_PACING_RATE */
        return 0;
    default: return -1;
    }
}

/*
 * Linux IP / IPv6 / TCP levels (PLAN 86).  libc6-shim maps only a few
 * options and PANICs (aborts the process) on any other ("Unknown linux tcp
 * option"), and it sends IPv6 options to the IPv4 level (IPPROTO_IP
 * instead of IPPROTO_IPV6, src/libc/sys/socket.c).  So these levels are
 * handled here entirely: known options mapped, Linux-only tuning accepted
 * and ignored, anything else ENOPROTOOPT (what Linux answers for an option
 * it does not have) instead of an abort.
 * Returns the FreeBSD level and sets *bsd (0 = ignore), or -1 unknown.
 */
#define LINUX_SOL_IP   0
#define LINUX_SOL_TCP  6
#define LINUX_SOL_IPV6 41
static int bsd_level_opt(int level, int opt, int *bsd)
{
    *bsd = -1;
    switch (level)
    {
    case LINUX_SOL_IP:
        switch (opt)
        {
        case 1:  *bsd = IP_TOS; break;
        case 2:  *bsd = IP_TTL; break;
        case 10: *bsd = IP_DONTFRAG; break;        /* IP_MTU_DISCOVER, value mapped below */
        case 13: *bsd = IP_RECVTOS; break;
        case 33: *bsd = IP_MULTICAST_TTL; break;
        case 34: *bsd = IP_MULTICAST_LOOP; break;
        case 11:                                   /* IP_RECVERR */
        case 15:                                   /* IP_FREEBIND */
        case 49:                                   /* IP_BIND_ADDRESS_NO_PORT */
            *bsd = 0; break;
        }
        return IPPROTO_IP;
    case LINUX_SOL_IPV6:
        switch (opt)
        {
        case 16: *bsd = IPV6_UNICAST_HOPS; break;
        case 18: *bsd = IPV6_MULTICAST_HOPS; break;
        case 26: *bsd = IPV6_V6ONLY; break;
        case 62: *bsd = IPV6_DONTFRAG; break;
        case 67: *bsd = IPV6_TCLASS; break;
        case 23:                                   /* IPV6_MTU_DISCOVER */
        case 25:                                   /* IPV6_RECVERR */
            *bsd = 0; break;
        }
        return IPPROTO_IPV6;
    case LINUX_SOL_TCP:
        switch (opt)
        {
        case 1:  *bsd = TCP_NODELAY; break;
        case 2:  *bsd = TCP_MAXSEG; break;
        case 3:  *bsd = TCP_NOPUSH; break;         /* TCP_CORK */
        case 4:  *bsd = TCP_KEEPIDLE; break;
        case 5:  *bsd = TCP_KEEPINTVL; break;
        case 6:  *bsd = TCP_KEEPCNT; break;
        case 7:                                    /* TCP_SYNCNT */
        case 8:                                    /* TCP_LINGER2 */
        case 9:                                    /* TCP_DEFER_ACCEPT */
        case 10:                                   /* TCP_WINDOW_CLAMP */
        case 12:                                   /* TCP_QUICKACK */
        case 18:                                   /* TCP_USER_TIMEOUT */
        case 23:                                   /* TCP_FASTOPEN (server side) */
        case 30:                                   /* TCP_FASTOPEN_CONNECT */
            *bsd = 0; break;
        }
        return IPPROTO_TCP;
    }
    return -1;
}

/* FreeBSD errno value -> Linux (SO_ERROR hands back an errno as data,
 * which nobody translates: a refused connect read as Linux 61 ENODATA) */
static int lnx_errno_val(int e)
{
    if (e >= 0 && e <= 34) return e;
    switch (e)
    {
    case EAGAIN: return 11;          case EINPROGRESS: return 115;   case EALREADY: return 114;
    case ENOTSOCK: return 88;        case EDESTADDRREQ: return 89;   case EMSGSIZE: return 90;
    case EPROTOTYPE: return 91;      case ENOPROTOOPT: return 92;    case EPROTONOSUPPORT: return 93;
    case EOPNOTSUPP: return 95;      case EAFNOSUPPORT: return 97;   case EADDRINUSE: return 98;
    case EADDRNOTAVAIL: return 99;   case ENETDOWN: return 100;      case ENETUNREACH: return 101;
    case ENETRESET: return 102;      case ECONNABORTED: return 103;  case ECONNRESET: return 104;
    case ENOBUFS: return 105;        case EISCONN: return 106;       case ENOTCONN: return 107;
    case ESHUTDOWN: return 108;      case ETIMEDOUT: return 110;     case ECONNREFUSED: return 111;
    case EHOSTDOWN: return 112;      case EHOSTUNREACH: return 113;  case ENAMETOOLONG: return 36;
    case ENOSYS: return 38;          case ELOOP: return 40;          case EOVERFLOW: return 75;
    default: return e;
    }
}

/* a failed FreeBSD syscall made here: errno as Linux numbers it (the
 * module reads errno directly; nothing translates it after us) */
static int sys_lnx(long r)
{
    if (r == -1) errno = lnx_errno_val(errno);
    return (int)r;
}

static int sockopt_logged;
static void log_sockopt(const char *what, int fd, int level, int opt, int r)
{
    if (sockopt_logged++ < 64)
        fprintf(stderr, "eac-netfix: %s(fd %d, level %d, opt %d) = %d%s\n", what, fd, level, opt, r,
                r ? " (unknown option: ENOPROTOOPT)" : "");
}

typedef int (*setsockopt_fn)(int, int, int, const void *, socklen_t);
typedef int (*getsockopt_fn)(int, int, int, void *, socklen_t *);

/* libc6-shim's versions, for levels we do not handle. */
static void *next_sym(const char *name)
{
    return dlvsym(RTLD_NEXT, name, "GLIBC_2.2.5");
}

EXPORT int eac_setsockopt(int fd, int level, int opt, const void *val, socklen_t len)
{
    static setsockopt_fn next;
    int bsd;

    if (level == LINUX_SOL_SOCKET)
    {
        if ((bsd = bsd_so_opt(opt)) < 0) { errno = 92; return -1;   /* Linux ENOPROTOOPT */ }
        /* PLAN 135: SO_PRIORITY as Linux checks it: int, 0..6 for a normal
         * user, anything else EPERM (CAP_NET_ADMIN); then no effect. */
        if (opt == 12)
        {
            if (!val || len < sizeof(int)) { errno = 22; return -1; }   /* Linux EINVAL */
            if ((*(const int *)val < 0 || *(const int *)val > 6) && geteuid() != 0)
            { errno = 1; return -1; }                                   /* Linux EPERM */
            return 0;
        }
        if (bsd == 0) return 0;
        /* the FreeBSD syscall itself: a plain setsockopt() call here could
         * bind to our own GLIBC_2.2.5 definition */
        return sys_lnx(syscall(SYS_setsockopt, fd, SOL_SOCKET, bsd, val, len));
    }
    {
        int blevel = bsd_level_opt(level, opt, &bsd);
        if (blevel >= 0)
        {
            int v;
            if (bsd < 0) { log_sockopt("setsockopt", fd, level, opt, -1); errno = 92; return -1;   /* Linux ENOPROTOOPT */ }
            if (bsd == 0) return 0;
            if (level == LINUX_SOL_IP && opt == 10 && val && len >= sizeof(int))
            {
                /* PLAN 135: Linux sets DF only for DO (2) and PROBE (3);
                 * DONT, WANT, INTERFACE, OMIT let datagrams fragment.
                 * Values past OMIT (5) are EINVAL on Linux. */
                v = *(const int *)val;
                if (v < 0 || v > 5) { errno = 22; return -1; }   /* Linux EINVAL */
                v = (v == 2 || v == 3);
                val = &v; len = sizeof(v);
            }
            return sys_lnx(syscall(SYS_setsockopt, fd, blevel, bsd, val, len));
        }
    }
    if (!next && !(next = (setsockopt_fn)next_sym("setsockopt"))) { errno = 38; return -1; }   /* Linux ENOSYS */
    return next(fd, level, opt, val, len);
}

/*
 * PLAN 135: Linux getsockopt(IPPROTO_TCP, TCP_INFO).  FreeBSD's struct
 * tcp_info matches Linux's first 104 bytes, but state numbers differ and
 * FreeBSD counts cwnd/ssthresh in bytes where Linux counts segments.  The
 * same conversion as linux64.ko's linux_get_tcp_info (kernel patch
 * patch-linux-net-view.diff), so both Proton stacks answer alike.
 */
struct lnx_tcp_info                    /* Linux 6.7+ layout, 248 bytes */
{
    uint8_t  state, ca_state, retransmits, probes, backoff, options, wscale, flags;
    uint32_t rto, ato, snd_mss, rcv_mss, unacked, sacked, lost, retrans, fackets;
    uint32_t last_data_sent, last_ack_sent, last_data_recv, last_ack_recv;
    uint32_t pmtu, rcv_ssthresh, rtt, rttvar, snd_ssthresh, snd_cwnd, advmss, reordering;
    uint32_t rcv_rtt, rcv_space, total_retrans;
    uint64_t pacing_rate, max_pacing_rate, bytes_acked, bytes_received;
    uint32_t segs_out, segs_in, notsent_bytes, min_rtt, data_segs_in, data_segs_out;
    uint64_t delivery_rate, busy_time, rwnd_limited, sndbuf_limited;
    uint32_t delivered, delivered_ce;
    uint64_t bytes_sent, bytes_retrans;
    uint32_t dsack_dups, reord_seen, rcv_ooopack, snd_wnd, rcv_wnd, rehash;
    uint16_t total_rto, total_rto_recoveries;
    uint32_t total_rto_time;
};
_Static_assert(sizeof(struct lnx_tcp_info) == 248, "Linux struct tcp_info is 248 bytes");

static uint8_t lnx_tcp_state(int s)
{
    switch (s)
    {
    case TCPS_ESTABLISHED: return 1;  case TCPS_SYN_SENT: return 2;   case TCPS_SYN_RECEIVED: return 3;
    case TCPS_FIN_WAIT_1: return 4;   case TCPS_FIN_WAIT_2: return 5; case TCPS_TIME_WAIT: return 6;
    case TCPS_CLOSED: return 7;       case TCPS_CLOSE_WAIT: return 8; case TCPS_LAST_ACK: return 9;
    case TCPS_LISTEN: return 10;      case TCPS_CLOSING: return 11;
    }
    return 7;
}

static int lnx_get_tcp_info(int fd, void *val, socklen_t *len)
{
    struct tcp_info b;
    struct lnx_tcp_info l;
    socklen_t blen = sizeof(b);
    uint32_t mss;

    if (!val || !len || (int)*len < 0) { errno = 22; return -1; }       /* Linux EINVAL */
    if (sys_lnx(syscall(SYS_getsockopt, fd, IPPROTO_TCP, TCP_INFO, &b, &blen)) < 0) return -1;
    memset(&l, 0, sizeof(l));
    l.state = lnx_tcp_state(b.tcpi_state);
    l.options = b.tcpi_options & 0x0f;                  /* TIMESTAMPS/SACK/WSCALE/ECN: same bits */
    l.wscale = b.tcpi_snd_wscale | (b.tcpi_rcv_wscale << 4);
    l.rto = b.tcpi_rto;                                 /* usec on both */
    l.snd_mss = b.tcpi_snd_mss;
    l.rcv_mss = b.tcpi_rcv_mss;
    l.last_data_recv = b.tcpi_last_data_recv;           /* msec on both */
    l.rtt = b.tcpi_rtt;
    l.rttvar = b.tcpi_rttvar;
    mss = b.tcpi_snd_mss ? b.tcpi_snd_mss : 1;
    l.snd_cwnd = b.tcpi_snd_cwnd / mss;                 /* bytes -> segments */
    l.snd_ssthresh = b.tcpi_snd_ssthresh >= 0x7fffffff / mss * mss ? 0x7fffffff : b.tcpi_snd_ssthresh / mss;
    l.advmss = b.tcpi_snd_mss;
    l.pmtu = b.tcpi_snd_mss + 40;
    l.reordering = 3;
    l.rcv_space = l.rcv_ssthresh = l.rcv_wnd = b.tcpi_rcv_space;
    l.total_retrans = b.tcpi_snd_rexmitpack;
    l.rcv_ooopack = b.tcpi_rcv_ooopack;
    l.snd_wnd = b.tcpi_snd_wnd;
    l.delivered_ce = b.tcpi_delivered_ce;
    if (*len > sizeof(l)) *len = sizeof(l);             /* Linux: min(optlen, sizeof) */
    memcpy(val, &l, *len);
    return 0;
}

EXPORT int eac_getsockopt(int fd, int level, int opt, void *val, socklen_t *len)
{
    static getsockopt_fn next;
    int bsd;

    if (level == LINUX_SOL_SOCKET)
    {
        if ((bsd = bsd_so_opt(opt)) < 0) { errno = 92; return -1;   /* Linux ENOPROTOOPT */ }
        if (bsd == 0)
        {
            /* ignored option: report 0 */
            if (val && len && *len >= sizeof(int)) { *(int *)val = 0; *len = sizeof(int); }
            return 0;
        }
        {
            int r = sys_lnx(syscall(SYS_getsockopt, fd, SOL_SOCKET, bsd, val, len));
            if (r == 0 && opt == 4 && val && len && *len >= sizeof(int))   /* SO_ERROR: Linux errno */
                *(int *)val = lnx_errno_val(*(int *)val);
            return r;
        }
    }
    if (level == LINUX_SOL_TCP && opt == 11)            /* PLAN 135: TCP_INFO */
        return lnx_get_tcp_info(fd, val, len);
    {
        int blevel = bsd_level_opt(level, opt, &bsd);
        if (blevel >= 0)
        {
            int r;
            if (bsd < 0) { log_sockopt("getsockopt", fd, level, opt, -1); errno = 92; return -1;   /* Linux ENOPROTOOPT */ }
            if (bsd == 0)
            {
                if (val && len && *len >= sizeof(int)) { *(int *)val = 0; *len = sizeof(int); }
                return 0;
            }
            r = sys_lnx(syscall(SYS_getsockopt, fd, blevel, bsd, val, len));
            if (r == 0 && level == LINUX_SOL_IP && opt == 10 && val && len && *len >= sizeof(int))
                *(int *)val = *(int *)val ? 2 : 1;     /* DONTFRAG -> IP_PMTUDISC_DO, else WANT */
            return r;
        }
    }
    if (!next && !(next = (getsockopt_fn)next_sym("getsockopt"))) { errno = 38; return -1; }   /* Linux ENOSYS */
    return next(fd, level, opt, val, len);
}

/*
 * sysconf/__sysconf@GLIBC_2.2.5: libc6-shim aborts on names it does not
 * know ("shim_sysconf_impl(4) is not implemented" = Linux _SC_OPEN_MAX),
 * which killed EAC's module right after it read /proc/self/maps
 * (Helldivers 2, EAC error 210 "Unexpected error. (#1)", PLAN 39).
 *
 * Linux _SC_* numbers (glibc bits/confname.h, an enum) differ from
 * FreeBSD's, so known names are translated and answered by FreeBSD's own
 * sysconf.  _SC_CLK_TCK goes on to libc6-shim (it must agree with the
 * shim's times()).  Any other name gets -1/EINVAL, glibc's answer for a
 * name it does not know, never an abort.
 */
__asm__(".symver eac_sysconf,sysconf@@GLIBC_2.2.5");
__asm__(".symver eac___sysconf,__sysconf@GLIBC_2.2.5");

/* Linux _SC_ value -> FreeBSD _SC_ value, -1 if not translated here. */
static int bsd_sc_name(int linux_name)
{
    switch (linux_name)
    {
    case 0:   return _SC_ARG_MAX;
    case 1:   return _SC_CHILD_MAX;
    case 3:   return _SC_NGROUPS_MAX;
    case 4:   return _SC_OPEN_MAX;           /* RLIMIT_NOFILE soft limit on both */
    case 5:   return _SC_STREAM_MAX;
    case 6:   return _SC_TZNAME_MAX;
    case 29:  return _SC_VERSION;
    case 30:  return _SC_PAGESIZE;
    case 43:  return _SC_LINE_MAX;
    case 60:  return _SC_IOV_MAX;
    case 69:  return _SC_GETGR_R_SIZE_MAX;
    case 70:  return _SC_GETPW_R_SIZE_MAX;
    case 71:  return _SC_LOGIN_NAME_MAX;
    case 72:  return _SC_TTY_NAME_MAX;
    case 75:  return _SC_THREAD_STACK_MIN;
    case 83:  return _SC_NPROCESSORS_CONF;
    case 84:  return _SC_NPROCESSORS_ONLN;
    case 85:  return _SC_PHYS_PAGES;
    case 149: return _SC_MONOTONIC_CLOCK;
    case 173: return _SC_SYMLOOP_MAX;
    case 180: return _SC_HOST_NAME_MAX;
    default:  return -1;
    }
}

typedef long (*sysconf_fn)(int);

/* FreeBSD libc's sysconf.  Not a plain sysconf() call: inside this
 * library that name binds to our own GLIBC_2.2.5 definition. */
static sysconf_fn bsd_sysconf(void)
{
    static sysconf_fn fn;
    void *libc;

    if (!fn && (libc = dlopen("libc.so.7", RTLD_LAZY | RTLD_NOLOAD)))
        fn = (sysconf_fn)dlvsym(libc, "sysconf", "FBSD_1.0");
    return fn;
}

EXPORT long eac_sysconf(int name)
{
    static sysconf_fn next;
    sysconf_fn bsd;
    int b;

    if (name == 86 && (bsd = bsd_sysconf()))     /* _SC_AVPHYS_PAGES: free pages */
    {
        unsigned int free_pages = 0;
        size_t len = sizeof(free_pages);
        if (sysctlbyname("vm.stats.vm.v_free_count", &free_pages, &len, NULL, 0) == 0) return free_pages;
    }
    if ((b = bsd_sc_name(name)) >= 0 && (bsd = bsd_sysconf())) return bsd(b);
    if (name == 2 && (next || (next = (sysconf_fn)next_sym("sysconf")))) return next(name);  /* CLK_TCK */
    errno = EINVAL;                              /* glibc's answer for an unknown name */
    return -1;
}

EXPORT long eac___sysconf(int name)
{
    return eac_sysconf(name);
}

/*
 * ptrace@GLIBC_2.2.5: libc6-shim has none ("shim_ptrace is not implemented"
 * + abort), which killed EAC's module right after it read /proc/self/maps
 * (Helldivers 2, EAC 210 "Unexpected error. (#1)" again, PLAN 40).
 *
 * The common Linux requests are mapped to FreeBSD ptrace(2) (Linux numbers
 * from <sys/ptrace.h> of glibc).  Words are 8 bytes on Linux, but FreeBSD
 * PT_READ_D/PT_WRITE_D move an int, so PEEK/POKE use PT_IO.  Requests with
 * no safe mapping fail with EIO instead of aborting.  Every call prints one
 * line on stderr (the Proton log) so the next run shows what EAC asked for.
 */
#include <sys/ptrace.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <machine/reg.h>
#include <sys/uio.h>

__asm__(".symver eac_ptrace,ptrace@@GLIBC_2.2.5");

/* Linux <-> FreeBSD signal numbers.  1-6, 8, 9, 11, 13-15 are equal on
 * both; this table holds the ones that differ (Linux number, FreeBSD
 * number).  libc6-shim maps only the equal ones and asserts on the rest
 * (its SIGSTOP/SIGCHLD/SIGUSR1... cases are commented out). */
static const struct { int lnx, bsd; } sig_map[] =
{
    { 7, SIGBUS }, { 10, SIGUSR1 }, { 12, SIGUSR2 }, { 17, SIGCHLD },
    { 18, SIGCONT }, { 19, SIGSTOP }, { 20, SIGTSTP }, { 21, SIGTTIN },
    { 22, SIGTTOU }, { 23, SIGURG }, { 24, SIGXCPU }, { 25, SIGXFSZ },
    { 26, SIGVTALRM }, { 27, SIGPROF }, { 28, SIGWINCH }, { 29, SIGIO },
    { 31, SIGSYS },
};

static int same_signo(int s)
{
    return (s >= 0 && s <= 6) || s == 8 || s == 9 || s == 11 || (s >= 13 && s <= 15);
}

/* Linux signal number -> FreeBSD, -1 if none. */
static int bsd_signo(long s)
{
    unsigned int i;
    if (same_signo((int)s)) return (int)s;
    for (i = 0; i < sizeof(sig_map) / sizeof(sig_map[0]); i++) if (sig_map[i].lnx == s) return sig_map[i].bsd;
    return -1;
}

/* FreeBSD signal number -> Linux (unknown ones pass through). */
static int linux_signo(int s)
{
    unsigned int i;
    if (same_signo(s)) return s;
    for (i = 0; i < sizeof(sig_map) / sizeof(sig_map[0]); i++) if (sig_map[i].bsd == s) return sig_map[i].lnx;
    return s;
}

/* FreeBSD ptrace(2) itself: a plain ptrace() here would bind to our own
 * GLIBC_2.2.5 definition. */
static long bsd_ptrace(int req, pid_t pid, void *addr, int data)
{
    return syscall(SYS_ptrace, req, pid, addr, data);
}

/* What we remember per traced pid.  FreeBSD has no per-tracee options
 * (TRACESYSGOOD changes the syscall-stop wait status), and a child of a
 * Wine thread runs its raw Linux syscalls through winesud + Wine's SIGSYS
 * handler (PLAN 45): the tracer must see one Linux syscall, not the
 * signal and the FreeBSD syscalls of the emulation. */
#define LNX_PTRACE_O_TRACESYSGOOD 1
#define WINESUD_SI_CODE 2              /* SIGSYS si_code from winesud.ko */
enum { RUN_NONE, RUN_SYSCALL, RUN_CONT };
struct tstate
{
    pid_t pid;
    long opts;          /* PTRACE_SETOPTIONS */
    int run;            /* how the tracer last resumed it */
    int in_emul;        /* between a blocked syscall and the handler's sigreturn */
    int fake_exit;      /* this stop (sigreturn exit) is shown as blocked_nr's exit */
    long blocked_nr;    /* Linux number of the blocked (emulated) syscall */
    int at_exec;        /* stopped at the exec event (shown as PTRACE_EVENT_EXEC) */
    int exec_scx_pending, exec_scx_now;   /* Linux's extra execve exit stop, faked */
    int linux_abi;      /* it exec'd a Linux program: numbers are Linux already */
    unsigned long eventmsg;               /* PTRACE_GETEVENTMSG */
    long main_lwp;      /* the traced thread (Linux traces threads, FreeBSD processes) */
};
static struct tstate tstates[16];

static struct tstate *tstate(pid_t pid, int create)
{
    unsigned int i, free_slot = 16;
    for (i = 0; i < 16; i++)
    {
        if (tstates[i].pid == pid) return &tstates[i];
        if (!tstates[i].pid && free_slot == 16) free_slot = i;
    }
    if (!create || free_slot == 16) return NULL;
    memset(&tstates[free_slot], 0, sizeof(tstates[free_slot]));
    tstates[free_slot].pid = pid;
    return &tstates[free_slot];
}

static void set_trace_opts(pid_t pid, long opts)
{
    struct tstate *t = tstate(pid, 1);
    if (t) t->opts = opts;
}

static long get_trace_opts(pid_t pid)
{
    struct tstate *t = tstate(pid, 0);
    return t ? t->opts : 0;
}

/* The tracer resumed `pid` (run = RUN_SYSCALL or RUN_CONT).  Linux
 * PTRACE_CONT ends syscall tracing; FreeBSD's PT_SYSCALL bit stays in the
 * event mask until cleared, so after CONT EAC saw a syscall stop it did not
 * ask for (PLAN 45).  Clear it before PT_CONTINUE/PT_STEP/PT_DETACH. */
static void resumed(pid_t pid, int run)
{
    struct tstate *t = tstate(pid, 1);
    int mask;

    if (t) { t->run = run; t->fake_exit = 0; t->at_exec = 0; t->exec_scx_now = 0; }
    if (run != RUN_SYSCALL && syscall(SYS_ptrace, PT_GET_EVENT_MASK, pid, &mask, (int)sizeof(mask)) == 0
        && (mask & PTRACE_SYSCALL))
    {
        mask &= ~PTRACE_SYSCALL;
        syscall(SYS_ptrace, PT_SET_EVENT_MASK, pid, &mask, (int)sizeof(mask));
    }
}

/* Linux struct user_regs_struct (amd64), the PTRACE_GETREGS/SETREGS layout. */
struct linux_user_regs
{
    unsigned long r15, r14, r13, r12, rbp, rbx, r11, r10, r9, r8, rax, rcx, rdx, rsi, rdi,
                  orig_rax, rip, cs, eflags, rsp, ss, fs_base, gs_base, ds, es, fs, gs;
};

/* Is the stopped thread at a syscall entry/exit stop?  Sets *code to the
 * syscall number.  1 = entry, 2 = exit, 0 = not a syscall stop. */
static struct tstate *tstate(pid_t pid, int create);

static int syscall_stop(pid_t pid, long *code)
{
    struct ptrace_lwpinfo li;
    struct tstate *t = tstate(pid, 0);

    if (t && t->exec_scx_now) { *code = SYS_execve; return 2; }   /* faked, see eac_wait4 */
    if (syscall(SYS_ptrace, PT_LWPINFO, pid, &li, (int)sizeof(li)) == -1) return 0;
    *code = li.pl_syscall_code;
    /* FreeBSD stops once after a successful exec, flagged EXEC (+ SCX);
     * Linux shows an exec event there, not a syscall stop (PLAN 46). */
    if (li.pl_flags & PL_FLAG_EXEC) return 0;
    if (li.pl_flags & PL_FLAG_SCE) return 1;
    if (li.pl_flags & PL_FLAG_SCX) return 2;
    return 0;
}

/* FreeBSD syscall number -> Linux (amd64) for orig_rax at a syscall stop:
 * EAC reads its traced child's syscall number (PLAN 44).  Only calls a
 * forked child plausibly makes; unknown numbers stay as they are. */
static long linux_sysno(long bsd)
{
    switch (bsd)
    {
    case 1:   return 60;    /* exit */
    case 3:   return 0;     /* read */
    case 4:   return 1;     /* write */
    case 5:   return 2;     /* open */
    case 6:   return 3;     /* close */
    case 20:  return 39;    /* getpid */
    case 24:  return 102;   /* getuid */
    case 37:  return 62;    /* kill */
    case 39:  return 110;   /* getppid */
    case 73:  return 11;    /* munmap */
    case 74:  return 10;    /* mprotect */
    case 240: return 35;    /* nanosleep */
    case 331: return 24;    /* sched_yield */
    case 431: return 60;    /* thr_exit */
    case 432: return 186;   /* thr_self -> gettid */
    case 477: return 9;     /* mmap */
    case 478: return 8;     /* lseek */
    case 499: return 257;   /* openat */
    case 551: return 5;     /* fstat */
    default:  return bsd;
    }
}

/* FreeBSD struct reg -> Linux user_regs_struct.  orig_rax is the syscall
 * number at a syscall stop and -1 otherwise, and rax is -ENOSYS at a
 * syscall-entry stop, as on Linux.  fs/gs bases are not in struct reg. */
static long linux_getregs(pid_t pid, struct linux_user_regs *l)
{
    struct reg r;
    long code = -1;
    int stop;

    if (syscall(SYS_ptrace, PT_GETREGS, pid, &r, 0) == -1) return -1;
    stop = syscall_stop(pid, &code);
    memset(l, 0, sizeof(*l));
    l->r15 = r.r_r15; l->r14 = r.r_r14; l->r13 = r.r_r13; l->r12 = r.r_r12;
    l->rbp = r.r_rbp; l->rbx = r.r_rbx; l->r11 = r.r_r11; l->r10 = r.r_r10;
    l->r9 = r.r_r9; l->r8 = r.r_r8; l->rcx = r.r_rcx; l->rdx = r.r_rdx;
    l->rsi = r.r_rsi; l->rdi = r.r_rdi; l->rip = r.r_rip; l->cs = r.r_cs;
    l->eflags = r.r_rflags; l->rsp = r.r_rsp; l->ss = r.r_ss;
    l->ds = r.r_ds; l->es = r.r_es; l->fs = r.r_fs; l->gs = r.r_gs;
    {
        struct tstate *t = tstate(pid, 0);
        long nr = -1;

        if (stop && t && t->fake_exit) nr = t->blocked_nr;   /* emulated Linux call returning */
        else if (stop && t && t->linux_abi) nr = code;       /* Linuxulator: Linux numbers already */
        else if (stop && code >= SYS_MAXSYSCALL)
        {
            /* winesud blocked it (code = an invalid number) and left every
             * register alone: rax still holds the Linux number. */
            nr = r.r_rax;
        }
        else if (stop) nr = linux_sysno(code);
        if (stop && !(t && t->fake_exit))
        {
            /* FreeBSD's fast syscall entry parks the user's r10 in the
             * rcx slot; `syscall` itself put rip in rcx and rflags in r11
             * (what Linux shows).  After sigreturn the frame is complete. */
            l->r10 = r.r_rcx; l->rcx = r.r_rip; l->r11 = r.r_rflags;
        }
        l->orig_rax = (unsigned long)nr;
    }
    l->rax = (stop == 1) ? (unsigned long)-38 : r.r_rax;      /* -ENOSYS at entry */
    return 0;
}

/* Linux user_regs_struct -> FreeBSD (general registers only; segment
 * registers stay as the kernel has them, it rejects bad selectors). */
static long linux_setregs(pid_t pid, const struct linux_user_regs *l)
{
    struct reg r;

    if (syscall(SYS_ptrace, PT_GETREGS, pid, &r, 0) == -1) return -1;
    r.r_r15 = l->r15; r.r_r14 = l->r14; r.r_r13 = l->r13; r.r_r12 = l->r12;
    r.r_rbp = l->rbp; r.r_rbx = l->rbx; r.r_r11 = l->r11; r.r_r10 = l->r10;
    r.r_r9 = l->r9; r.r_r8 = l->r8; r.r_rax = l->rax; r.r_rcx = l->rcx;
    r.r_rdx = l->rdx; r.r_rsi = l->rsi; r.r_rdi = l->rdi; r.r_rip = l->rip;
    r.r_rflags = l->eflags; r.r_rsp = l->rsp;
    {
        long code;
        struct tstate *t = tstate(pid, 0);
        if (syscall_stop(pid, &code) && !(t && t->fake_exit))
            r.r_rcx = l->r10;             /* r10 lives in the rcx slot here (see getregs) */
    }
    return syscall(SYS_ptrace, PT_SETREGS, pid, &r, 0);
}

/* PTRACE_GETREGSET/SETREGSET (0x4204/0x4205): addr = note type, data =
 * struct iovec.  NT_PRSTATUS (1) = Linux user_regs_struct, NT_PRFPREG (2)
 * = the 512-byte FXSAVE area, same layout as FreeBSD struct fpreg on
 * amd64.  iov_len is cut to what was copied, as Linux does (PLAN 44). */
/* FreeBSD si_code -> Linux.  The "who sent it" codes differ (FreeBSD
 * 0x1000x, Linux 0 and below); fault codes (SEGV_MAPERR = 1, ...) and
 * CLD_* are the same small numbers on both. */
static int linux_si_code(int c)
{
    switch (c)
    {
    case SI_USER:    return 0;       /* kill() */
    case SI_QUEUE:   return -1;
    case SI_TIMER:   return -2;
    case SI_MESGQ:   return -3;
    case SI_ASYNCIO: return -4;
    case SI_LWP:     return -6;      /* thr_kill = Linux tgkill: SI_TKILL */
    case SI_KERNEL:  return 0x80;
    default:         return c;
    }
}

/*
 * PTRACE_GETSIGINFO with what Linux reports at each kind of stop (PLAN 48).
 * EAC asks for it at the exec event and stopped with 210 when the answer
 * was FreeBSD's (PLAN 47).  Linux (kernel/ptrace.c ptrace_do_notify, signal.c):
 *  - syscall stop:  si_signo SIGTRAP, si_code SIGTRAP|0x80 with
 *    PTRACE_O_TRACESYSGOOD (0x85), else SIGTRAP (5);
 *  - exec event:    si_signo SIGTRAP, si_code SIGTRAP | PTRACE_EVENT_EXEC<<8
 *    (0x405) with PTRACE_O_TRACEEXEC, else a plain SIGTRAP sent by the
 *    tracee to itself (si_code SI_USER = 0);
 *  - signal stop:   the signal's own siginfo, numbers translated;
 *  in the first two si_pid/si_uid are the tracee's.
 * Linux siginfo_t (amd64, 128 bytes): int signo, errno, code; 4 bytes pad;
 * union at 16: { pid, uid } for kill/ptrace, { addr } for faults.
 */
static long linux_siginfo(pid_t pid, void *data)
{
    struct ptrace_lwpinfo li;
    struct tstate *t = tstate(pid, 0);
    long code;
    int *si = data, kind;

    if (syscall(SYS_ptrace, PT_LWPINFO, pid, &li, (int)sizeof(li)) == -1) return -1;
    if (!si) return 0;
    memset(si, 0, 128);
    si[4] = pid;                                     /* si_pid */
    si[5] = getuid();                                /* si_uid: one account, the tracee is ours */
    if (t && (t->at_exec || (li.pl_flags & PL_FLAG_EXEC)) && !t->exec_scx_now)
    {
        si[0] = SIGTRAP;
        si[2] = (t->opts & 0x10) ? (SIGTRAP | (4 << 8)) : 0;
    }
    else if ((kind = syscall_stop(pid, &code)) != 0)
    {
        si[0] = SIGTRAP;
        si[2] = (get_trace_opts(pid) & LNX_PTRACE_O_TRACESYSGOOD) ? (SIGTRAP | 0x80) : SIGTRAP;
    }
    else if (li.pl_flags & PL_FLAG_SI)
    {
        si[0] = linux_signo(li.pl_siginfo.si_signo);
        si[1] = li.pl_siginfo.si_errno;
        si[2] = linux_si_code(li.pl_siginfo.si_code);
        if (li.pl_siginfo.si_signo == SIGSEGV || li.pl_siginfo.si_signo == SIGBUS
            || li.pl_siginfo.si_signo == SIGILL || li.pl_siginfo.si_signo == SIGFPE
            || (li.pl_siginfo.si_signo == SIGTRAP && li.pl_siginfo.si_code > 0 && li.pl_siginfo.si_code < SI_USER))
            *(void **)(si + 4) = li.pl_siginfo.si_addr;               /* fault: si_addr instead */
        else if (li.pl_siginfo.si_code == 0 && li.pl_siginfo.si_pid == 0)
        {
            /* FreeBSD kept no sender (seen for the child's own thr_kill
             * SIGSTOP: the stop path drops the queued ksiginfo).  The only
             * such stop in EAC's handshake is the child's raise(), which on
             * Linux is tgkill from itself: SI_TKILL, si_pid = the child. */
            si[2] = -6;
        }
        else
        {
            si[4] = li.pl_siginfo.si_pid;
            si[5] = li.pl_siginfo.si_uid;
        }
    }
    else
    {
        si[0] = SIGTRAP;                             /* stop with no siginfo: show a kernel SIGTRAP */
        si[2] = 0x80;
    }
    fprintf(stderr, "eac-netfix: GETSIGINFO pid %d -> signo %d code %#x pid %d (FreeBSD flags %#x)\n",
            (int)pid, si[0], si[2], si[4], li.pl_flags);
    return 0;
}

static long linux_regset(int set, pid_t pid, long type, struct iovec *iov)
{
    if (!iov) { errno = EFAULT; return -1; }
    if (type == 1)
    {
        struct linux_user_regs l;
        size_t n = iov->iov_len < sizeof(l) ? iov->iov_len : sizeof(l);
        if (set)
        {
            if (linux_getregs(pid, &l) == -1) return -1;   /* keep what isn't written */
            memcpy(&l, iov->iov_base, n);
            /* what the tracer makes the child run (PLAN 53: EAC calls a
             * function in its game child with a fake return address) */
            fprintf(stderr, "eac-netfix: SETREGSET pid %d rip %#lx rsp %#lx rax %#lx rdi %#lx rsi %#lx rdx %#lx\n",
                    (int)pid, l.rip, l.rsp, l.rax, l.rdi, l.rsi, l.rdx);
            return linux_setregs(pid, &l);
        }
        if (linux_getregs(pid, &l) == -1) return -1;
        memcpy(iov->iov_base, &l, n);
        iov->iov_len = n;
        fprintf(stderr, "eac-netfix: GETREGSET pid %d orig_rax %ld rax %ld rip %#lx rdi %#lx\n",
                (int)pid, (long)l.orig_rax, (long)l.rax, l.rip, l.rdi);
        return 0;
    }
    if (type == 2)
    {
        struct fpreg f;
        size_t n = iov->iov_len < sizeof(f) ? iov->iov_len : sizeof(f);
        if (syscall(SYS_ptrace, PT_GETFPREGS, pid, &f, 0) == -1) return -1;
        if (set)
        {
            memcpy(&f, iov->iov_base, n);
            return syscall(SYS_ptrace, PT_SETFPREGS, pid, &f, 0);
        }
        memcpy(iov->iov_base, &f, n);
        iov->iov_len = n;
        return 0;
    }
    errno = EINVAL;                       /* NT_X86_XSTATE etc.: not mapped */
    return -1;
}

/* glibc: long ptrace(enum __ptrace_request, pid_t, void *addr, void *data) */
EXPORT long eac_ptrace(int req, ...)
{
    va_list ap;
    pid_t pid;
    void *addr, *data;
    long ret, word = 0;
    int sig;

    va_start(ap, req);
    pid = va_arg(ap, pid_t);
    addr = va_arg(ap, void *);
    data = va_arg(ap, void *);
    va_end(ap);

    switch (req)
    {
    case 0:  ret = bsd_ptrace(PT_TRACE_ME, 0, NULL, 0); break;            /* TRACEME */
    case 1: case 2:                                                       /* PEEKTEXT/DATA */
    {
        struct ptrace_io_desc io = { (req == 1) ? PIOD_READ_I : PIOD_READ_D, addr, &word, sizeof(word) };
        ret = bsd_ptrace(PT_IO, pid, (void *)&io, 0);
        if (ret == 0 && io.piod_len != sizeof(word)) { errno = EIO; ret = -1; }
        if (ret == 0) { errno = 0; ret = word; }                          /* glibc: value, errno 0 */
        break;
    }
    case 4: case 5:                                                       /* POKETEXT/DATA */
    {
        struct ptrace_io_desc io = { (req == 4) ? PIOD_WRITE_I : PIOD_WRITE_D, addr, &data, sizeof(data) };
        ret = bsd_ptrace(PT_IO, pid, (void *)&io, 0);
        if (ret == 0 && io.piod_len != sizeof(data)) { errno = EIO; ret = -1; }
        break;
    }
    case 7: case 9: case 17:                                              /* CONT, SINGLESTEP, DETACH */
        if ((sig = bsd_signo((long)data)) < 0) { errno = EIO; ret = -1; break; }
        resumed(pid, RUN_CONT);
        ret = bsd_ptrace(req == 7 ? PT_CONTINUE : req == 9 ? PT_STEP : PT_DETACH,
                         pid, (void *)1, sig);                            /* (caddr_t)1 = where it stopped */
        break;
    case 8:  ret = bsd_ptrace(PT_KILL, pid, NULL, 0); break;              /* KILL */
    case 16: ret = bsd_ptrace(PT_ATTACH, pid, NULL, 0); break;            /* ATTACH (stops it, as on Linux) */
    case 24:                                                              /* SYSCALL: run to next syscall entry/exit */
        if ((sig = bsd_signo((long)data)) < 0) { errno = EIO; ret = -1; break; }
        {
            struct tstate *t = tstate(pid, 0);
            if (t && t->at_exec)          /* Linux stops once more: the execve exit */
            {
                t->at_exec = 0;
                t->run = RUN_SYSCALL;
                t->exec_scx_pending = 1;  /* eac_wait4 reports it; the child stays stopped */
                ret = 0;
                break;
            }
        }
        resumed(pid, RUN_SYSCALL);
        ret = bsd_ptrace(PT_SYSCALL, pid, (void *)1, sig);
        break;
    case 12: ret = linux_getregs(pid, (struct linux_user_regs *)data); break;        /* GETREGS */
    case 13: ret = linux_setregs(pid, (const struct linux_user_regs *)data); break;  /* SETREGS */
    case 0x4200: set_trace_opts(pid, (long)data); ret = 0; break;         /* SETOPTIONS (remembered) */
    case 0x4204: case 0x4205:                                             /* GETREGSET, SETREGSET */
        ret = linux_regset(req == 0x4205, pid, (long)addr, (struct iovec *)data);
        break;
    case 0x4201:                                                          /* GETEVENTMSG */
    {
        struct tstate *t = tstate(pid, 0);
        if (data) *(unsigned long *)data = t ? t->eventmsg : 0;
        ret = 0;
        break;
    }
    case 0x4202:                                                          /* GETSIGINFO */
        ret = linux_siginfo(pid, data);
        break;
    default: errno = EIO; ret = -1; break; /* SEIZE, INTERRUPT, ...: no safe mapping yet */
    }
    sig = errno;                          /* fprintf may change errno; PEEK callers read it */
    fprintf(stderr, "eac-netfix: ptrace(req=%#x, pid=%d, addr=%p, data=%p) = %ld errno=%d\n",
            req, (int)pid, addr, data, ret, ret == -1 ? sig : 0);
    errno = sig;
    return ret;
}

/*
 * raise/kill/waitpid/wait4/wait@GLIBC_2.2.5 with all signal numbers
 * translated (PLAN 41).  EAC's anti-debug check forks a child that does
 * ptrace(PTRACE_TRACEME) + raise(SIGSTOP) while the parent waits for it to
 * stop.  libc6-shim asserted on raise(19) ("Assertion failed: (sig != -1),
 * function shim_raise_impl"), and its waitpid/wait4 pass FreeBSD's status
 * through, so a stopped child would report FreeBSD SIGSTOP 17 = Linux
 * SIGCHLD.  The FreeBSD syscalls are called directly: plain kill()/wait4()
 * here would bind to our own GLIBC_2.2.5 definitions.
 */
#include <sys/user.h>

/* A crash in a traced child (PLAN 60): which file and offset the faulting
 * rip and the code addresses on its stack belong to, from the child's
 * VMMAP (same uid), plus the thread.  One run then says what crashed. */
static char fault_vm[512 * 1024];
static void place_of(const char *vm, size_t len, unsigned long a, char *out, size_t n)
{
    const char *p = vm;
    snprintf(out, n, "?");
    while (p < vm + len)
    {
        const struct kinfo_vmentry *kve = (const struct kinfo_vmentry *)p;
        if (kve->kve_structsize <= 0) break;
        if (a >= kve->kve_start && a < kve->kve_end)
        {
            const char *path = kve->kve_path[0] ? kve->kve_path : "[anon]";
            const char *base = strrchr(path, '/');
            snprintf(out, n, "%s+%#lx%s", base ? base + 1 : path,
                     (unsigned long)(a - kve->kve_start + kve->kve_offset),
                     (kve->kve_protection & KVME_PROT_EXEC) ? "" : " (not code)");
            return;
        }
        p += kve->kve_structsize;
    }
}
static int is_code(const char *vm, size_t len, unsigned long a)
{
    const char *p = vm;
    while (p < vm + len)
    {
        const struct kinfo_vmentry *kve = (const struct kinfo_vmentry *)p;
        if (kve->kve_structsize <= 0) break;
        if (a >= kve->kve_start && a < kve->kve_end) return (kve->kve_protection & KVME_PROT_EXEC) != 0;
        p += kve->kve_structsize;
    }
    return 0;
}
static void log_fault_place(pid_t pid, const struct reg *rg, const struct ptrace_lwpinfo *li)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, (int)pid };
    size_t len = sizeof(fault_vm);
    unsigned long stack[48];
    struct ptrace_io_desc io;
    char where[300];
    int i, shown = 0;

    if (sysctl(mib, 4, fault_vm, &len, NULL, 0) == -1) return;
    place_of(fault_vm, len, rg->r_rip, where, sizeof(where));
    fprintf(stderr, "eac-netfix:   thread %d rip %#lx = %s; rsp %#lx rbp %#lx rdi %#lx rsi %#lx\n",
            (int)li->pl_lwpid, (unsigned long)rg->r_rip, where, (unsigned long)rg->r_rsp,
            (unsigned long)rg->r_rbp, (unsigned long)rg->r_rdi, (unsigned long)rg->r_rsi);
    io.piod_op = PIOD_READ_D;
    io.piod_offs = (void *)rg->r_rsp;
    io.piod_addr = stack;
    io.piod_len = sizeof(stack);
    if (syscall(SYS_ptrace, PT_IO, pid, &io, 0) == -1) return;
    for (i = 0; i < (int)(io.piod_len / sizeof(stack[0])) && shown < 12; i++)
    {
        if (!is_code(fault_vm, len, stack[i])) continue;
        place_of(fault_vm, len, stack[i], where, sizeof(where));
        fprintf(stderr, "eac-netfix:     stack+%#x: %s\n", i * 8, where);
        shown++;
    }
}

#include <sys/thr.h>
#include <sys/wait.h>
#include <sys/resource.h>

__asm__(".symver eac_raise,raise@@GLIBC_2.2.5");
__asm__(".symver eac_kill,kill@@GLIBC_2.2.5");
__asm__(".symver eac_waitpid,waitpid@@GLIBC_2.2.5");
__asm__(".symver eac_wait4,wait4@@GLIBC_2.2.5");
__asm__(".symver eac_wait,wait@@GLIBC_2.2.5");

EXPORT int eac_raise(int linux_sig)
{
    long tid;
    int sig = bsd_signo(linux_sig);

    if (sig < 0) { errno = EINVAL; return -1; }
    thr_self(&tid);
    return thr_kill(tid, sig);            /* raise() = signal to the calling thread */
}

EXPORT int eac_kill(pid_t pid, int linux_sig)
{
    int sig = bsd_signo(linux_sig);

    if (sig < 0) { errno = EINVAL; return -1; }
    /* Linux: SIGKILL kills a ptrace-stopped child at once.  FreeBSD leaves
     * it queued until the tracer resumes it (kern_sig.c tdsendsignal: "If
     * traced process is already stopped, then no further action is
     * necessary"), so the caller's waitpid() would hang.  PT_KILL kills it
     * now; it fails harmlessly (EBUSY/EPERM/ESRCH) when we are not its
     * tracer or it is not stopped, and plain kill() runs as before. */
    if (sig == SIGKILL && pid > 0 && syscall(SYS_ptrace, PT_KILL, pid, NULL, 0) == 0) return 0;
    return syscall(SYS_kill, pid, sig);
}

/* FreeBSD wait status -> Linux.  Same encoding (exit code << 8, stop:
 * sig << 8 | 0x7f, death: sig | 0x80 core) except the signal numbers and
 * "continued" (FreeBSD 0x13, Linux 0xffff). */
static int linux_wstatus(int st)
{
    if (WIFSTOPPED(st)) return (linux_signo(WSTOPSIG(st)) << 8) | 0x7f;
    if (WIFCONTINUED(st)) return 0xffff;
    if (WIFSIGNALED(st)) return linux_signo(WTERMSIG(st)) | (st & 0x80);
    return st;                            /* exited: identical */
}

/* Linux WNOHANG 1, WUNTRACED 2, WCONTINUED 8 (FreeBSD 4); __WALL/__WCLONE/
 * __WNOTHREAD (high bits) have no FreeBSD meaning: every child is waited. */
static int bsd_wopts(int lopts)
{
    return (lopts & 1 ? WNOHANG : 0) | (lopts & 2 ? WUNTRACED : 0) | (lopts & 8 ? WCONTINUED : 0);
}

/*
 * A raw Linux syscall in a traced child of a Wine thread (EAC's ptrace
 * self-check) is blocked by winesud and emulated by Wine's SIGSYS handler.
 * The kernel then shows the tracer: entry (code = invalid number, rax =
 * the Linux number), exit (nothing done yet), a SIGSYS stop, the
 * handler's own FreeBSD syscalls, and the sigreturn that writes the
 * result.  On Linux the tracer sees just entry and exit.  So: show the
 * entry, hide the rest, and show the sigreturn's exit stop as the Linux
 * call's exit (GETREGS then reports blocked_nr and the real result).
 * Returns 1 when the stop was hidden and the child resumed.
 */
/* Does `pid` now run a Linux program (Linuxulator)?  EAC's child execs a
 * Linux ELF it wrote into a memfd (PLAN 46). */
static int is_linux_abi(pid_t pid)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_SV_NAME, pid };
    char name[64] = "";
    size_t len = sizeof(name);

    if (sysctl(mib, 4, name, &len, NULL, 0) == -1) return 0;
    return !strncmp(name, "Linux", 5);
}

static int hide_stop(pid_t pid, int st)
{
    struct tstate *t = tstate(pid, 0);
    struct ptrace_lwpinfo li;
    int req;

    if (!t || !WIFSTOPPED(st)) return 0;
    if (syscall(SYS_ptrace, PT_LWPINFO, pid, &li, (int)sizeof(li)) == -1) return 0;
    req = (t->run == RUN_SYSCALL) ? PT_SYSCALL : PT_CONTINUE;
    /* Linux traces one thread: threads the tracee starts later are not
     * traced unless the tracer set PTRACE_O_TRACECLONE (8), so their
     * signals reach their handlers without a ptrace stop.  FreeBSD traces
     * the whole process and stops it for any thread's signal (PLAN 60
     * note).  Deliver such a signal at once and hide the stop (PLAN 72). */
    if (WSTOPSIG(st) != SIGTRAP && WSTOPSIG(st) != SIGSTOP && li.pl_lwpid != t->main_lwp
        && !(t->opts & 8) && !(li.pl_flags & (PL_FLAG_SCE | PL_FLAG_SCX | PL_FLAG_EXEC)))
    {
        fprintf(stderr, "eac-netfix: pid %d: signal %d of untraced thread %d delivered (stop hidden)\n",
                (int)pid, WSTOPSIG(st), (int)li.pl_lwpid);
        bsd_ptrace(req, pid, (void *)1, WSTOPSIG(st));
        return 1;
    }
    if (WSTOPSIG(st) == SIGSYS && (li.pl_flags & PL_FLAG_SI) && li.pl_siginfo.si_code == WINESUD_SI_CODE)
    {
        fprintf(stderr, "eac-netfix: pid %d: Linux syscall %ld emulated (SIGSYS stop hidden)\n",
                (int)pid, (long)li.pl_siginfo.si_trapno);
        bsd_ptrace(req, pid, (void *)1, SIGSYS);         /* deliver it: the handler emulates */
        return 1;
    }
    if (WSTOPSIG(st) != SIGTRAP || !(li.pl_flags & (PL_FLAG_SCE | PL_FLAG_SCX))) return 0;
    if ((li.pl_flags & PL_FLAG_SCX) && li.pl_syscall_code >= SYS_MAXSYSCALL)
    {
        t->in_emul = 1;                                  /* blocked call "returned" */
        bsd_ptrace(req, pid, (void *)1, 0);
        return 1;
    }
    if (t->in_emul)
    {
        if ((li.pl_flags & PL_FLAG_SCX) && li.pl_syscall_code == SYS_sigreturn)
        {
            t->in_emul = 0;
            t->fake_exit = 1;                            /* show as the Linux call's exit */
            return 0;
        }
        bsd_ptrace(req, pid, (void *)1, 0);              /* the handler's own syscalls */
        return 1;
    }
    if ((li.pl_flags & PL_FLAG_SCE) && li.pl_syscall_code >= SYS_MAXSYSCALL)
    {
        struct reg r;
        if (syscall(SYS_ptrace, PT_GETREGS, pid, &r, 0) == 0) t->blocked_nr = r.r_rax;
    }
    return 0;
}

EXPORT pid_t eac_wait4(pid_t pid, int *status, int lopts, struct rusage *ru)
{
    int st = 0;
    pid_t r;

    unsigned int i;

    /* Linux, PTRACE_SYSCALL from the exec event: one more stop, the
     * execve exit.  FreeBSD had only one stop; the child is still in it. */
    for (i = 0; i < 16; i++)
    {
        struct tstate *t = &tstates[i];
        if (!t->pid || !t->exec_scx_pending || (pid > 0 && pid != t->pid)) continue;
        t->exec_scx_pending = 0;
        t->exec_scx_now = 1;
        if (status) *status = (t->opts & LNX_PTRACE_O_TRACESYSGOOD) ? 0x857f : 0x57f;
        fprintf(stderr, "eac-netfix: wait4(%d) -> pid %d execve exit stop (faked)\n", (int)pid, (int)t->pid);
        return t->pid;
    }
    while ((r = syscall(SYS_wait4, pid, &st, bsd_wopts(lopts), ru)) > 0)
    {
        if (WIFSTOPPED(st))
        {
            /* The first stop of a tracee is its traced thread's (TRACEME's
             * raise(SIGSTOP), or the attach stop): remember that thread
             * for Linux's per-thread tracing (PLAN 72, hide_stop). */
            struct tstate *t = tstate(r, 1);
            struct ptrace_lwpinfo fl;
            if (t && !t->main_lwp && syscall(SYS_ptrace, PT_LWPINFO, r, &fl, (int)sizeof(fl)) == 0)
                t->main_lwp = fl.pl_lwpid;
        }
        if (!hide_stop(r, st)) break;
        st = 0;                           /* hidden; wait for the next stop (or 0 with WNOHANG) */
    }

    if (r > 0)
    {
        int lst = linux_wstatus(st), saved = errno;
        long code = -1;

        /* A ptrace syscall stop is a SIGTRAP stop on both systems; Linux
         * sets bit 0x80 in the signal when the tracer asked for
         * PTRACE_O_TRACESYSGOOD. */
        struct ptrace_lwpinfo li;
        if (WIFSTOPPED(st) && WSTOPSIG(st) == SIGTRAP && syscall_stop(r, &code)
            && (get_trace_opts(r) & LNX_PTRACE_O_TRACESYSGOOD))
            lst = ((SIGTRAP | 0x80) << 8) | 0x7f;
        else if (WIFSTOPPED(st) && WSTOPSIG(st) == SIGTRAP
                 && syscall(SYS_ptrace, PT_LWPINFO, r, &li, (int)sizeof(li)) == 0 && (li.pl_flags & PL_FLAG_EXEC))
        {
            /* Linux: with PTRACE_O_TRACEEXEC (0x10) an exec event stop,
             * status SIGTRAP | PTRACE_EVENT_EXEC (4) << 8; without it a
             * plain SIGTRAP.  GETEVENTMSG = the former thread id. */
            struct tstate *t = tstate(r, 1);
            int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, r };
            char path[256] = "?";
            size_t plen = sizeof(path);

            if (t) { t->at_exec = 1; t->eventmsg = r; t->linux_abi = is_linux_abi(r); t->main_lwp = li.pl_lwpid; }
            lst = (get_trace_opts(r) & 0x10) ? (((SIGTRAP | (4 << 8)) << 8) | 0x7f) : 0x57f;
            sysctl(mib, 4, path, &plen, NULL, 0);
            fprintf(stderr, "eac-netfix: pid %d exec'd %s (%s ABI)\n", (int)r, path,
                    t && t->linux_abi ? "Linux" : "FreeBSD");
            {
                /* What it exec'd with (PLAN 48): argv, NUL-separated. */
                int amib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ARGS, r };
                char args[512];
                size_t alen = sizeof(args) - 1, k;
                if (sysctl(amib, 4, args, &alen, NULL, 0) == 0)
                {
                    for (k = 0; k + 1 < alen; k++) if (!args[k]) args[k] = ' ';
                    args[alen] = 0;
                    fprintf(stderr, "eac-netfix: pid %d argv: %s\n", (int)r, args);
                }
            }
        }
        if (!WIFSTOPPED(st) && !WIFCONTINUED(st))  /* gone: free its slot */
        {
            struct tstate *t = tstate(r, 0);
            if (t) memset(t, 0, sizeof(*t));
        }
        if (WIFSTOPPED(st) && WSTOPSIG(st) != SIGTRAP && WSTOPSIG(st) != SIGSTOP)
        {
            /* a fault/signal stop (SIGSYS, SIGSEGV...): where (PLAN 53) */
            struct reg rg;
            struct ptrace_lwpinfo sli;
            if (syscall(SYS_ptrace, PT_GETREGS, r, &rg, 0) == 0)
                fprintf(stderr, "eac-netfix: pid %d stopped by signal %d at rip %#lx rax %#lx\n",
                        (int)r, WSTOPSIG(st), (unsigned long)rg.r_rip, (unsigned long)rg.r_rax);
            if (syscall(SYS_ptrace, PT_LWPINFO, r, &sli, (int)sizeof(sli)) == 0 && (sli.pl_flags & PL_FLAG_SI))
                fprintf(stderr, "eac-netfix:   si_code %d si_addr %p trapno %d\n", sli.pl_siginfo.si_code,
                        sli.pl_siginfo.si_addr, sli.pl_siginfo.si_trapno);
            if (WSTOPSIG(st) == SIGSEGV || WSTOPSIG(st) == SIGBUS || WSTOPSIG(st) == SIGILL || WSTOPSIG(st) == SIGABRT)
                log_fault_place(r, &rg, &sli);
        }
        if (WIFSTOPPED(st) || WIFSIGNALED(st))     /* traced children: show EAC's sequence */
            fprintf(stderr, "eac-netfix: wait4(%d) -> pid %d status %#x (FreeBSD %#x, syscall %ld)\n",
                    (int)pid, (int)r, lst, st, code);
        errno = saved;
        if (status) *status = lst;
    }
    return r;
}

/* Raw Linux ptrace (syscall 101) from EAC's own code, forwarded here by
 * ntdll's linux_syscall_emulate.  Returns the value or -errno, the raw
 * syscall convention (errno numbers used here are equal on both systems).
 * Raw PEEK* writes the word to *data, unlike the libc wrapper. */
EXPORT long eac_netfix_ptrace_raw(long req, long pid, long addr, long data)
{
    long r;

    if (req >= 1 && req <= 3)
    {
        errno = 0;
        r = eac_ptrace((int)req, (pid_t)pid, (void *)addr, NULL);
        if (r == -1 && errno) return -errno;
        if (data) *(long *)data = r;
        return 0;
    }
    r = eac_ptrace((int)req, (pid_t)pid, (void *)addr, (void *)data);
    return r == -1 ? -errno : r;
}

/* Raw Linux wait4 (syscall 61) from EAC's own code: after its
 * PTRACE_SYSCALL it polls the traced child with wait4(child, &st, WNOHANG)
 * as a raw syscall, not through libc (PLAN 43).  Same translation as the
 * libc wait4; returns the pid or -errno (ECHILD/EINTR/EINVAL are equal on
 * both systems). */
EXPORT long eac_netfix_wait4_raw(long pid, long status, long lopts, long ru)
{
    pid_t r = eac_wait4((pid_t)pid, (int *)status, (int)lopts, (struct rusage *)ru);
    return r == -1 ? -errno : r;
}

EXPORT pid_t eac_waitpid(pid_t pid, int *status, int lopts)
{
    return eac_wait4(pid, status, lopts, NULL);
}

EXPORT pid_t eac_wait(int *status)
{
    return eac_wait4(-1, status, 0, NULL);
}

/*
 * execve/execv/execvp/fexecve@GLIBC_2.2.5 (PLAN 52).  EAC's anti-debug
 * child re-execs our own Wine binary (the path it read from
 * /proc/self/exe) to run the game under EAC's trace.  At the game's entry
 * point EAC reads the child's /proc/<pid>/maps and looks for glibc, as it
 * did in its own process (PLAN 11-14).  On Linux, glibc is mapped there;
 * a fresh FreeBSD Wine has only libc.so.7 (shown as lib_c.so.7 on purpose).
 * So for that one re-exec, put our glibc stand-in (eac-glibc/libc.so.6,
 * next to this library) first in LD_PRELOAD.  Its symbols carry only the
 * GLIBC_2.2.5 version (eac-libc.map), so Wine's own dlopen@FBSD_1.0 calls
 * never bind to it.  Other execs pass through unchanged.  The real exec is
 * libc6-shim's GLIBC_2.2.5 one.
 */
#include <sys/user.h>
#include <limits.h>
#include <stdlib.h>
#include <fcntl.h>

__asm__(".symver eac_execve,execve@@GLIBC_2.2.5");
__asm__(".symver eac_execv,execv@@GLIBC_2.2.5");
__asm__(".symver eac_execvp,execvp@@GLIBC_2.2.5");
__asm__(".symver eac_fexecve,fexecve@@GLIBC_2.2.5");

typedef int (*execve_fn)(const char *, char *const[], char *const[]);
typedef int (*fexecve_fn)(int, char *const[], char *const[]);
extern char **environ;

/* Is `path` (or, with path NULL, the file open as `fd`) our own executable? */
static int is_own_exe(const char *path, int fd)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1 };
    char self[PATH_MAX], other[PATH_MAX];
    size_t len = sizeof(self);

    if (sysctl(mib, 4, self, &len, NULL, 0) == -1) return 0;
    if (path)
    {
        if (!realpath(path, other)) return 0;
    }
    else
    {
        struct kinfo_file kf;
        kf.kf_structsize = sizeof(kf);
        if (fcntl(fd, F_KINFO, &kf) == -1 || !kf.kf_path[0]) return 0;
        snprintf(other, sizeof(other), "%s", kf.kf_path);
    }
    return !strcmp(self, other);
}

/* envp with LD_PRELOAD=<our dir>/libc.so.6[:old value] and
 * WINELOADERNOEXEC=1.  The copy is never freed (exec follows).
 *
 * WINELOADERNOEXEC (PLAN 67): EAC injects its module into the new Wine at
 * its entry point.  Without the variable, Wine's __wine_main ->
 * check_command_line -> reexec_loader execs the loader a second time
 * (FreeBSD's pre_exec() always asks for it, to apply RLIMIT_DATA), which
 * throws the injected module away: the game then runs with no EAC inside,
 * never writes /tmp/eac_wine_pid_<pid> for the bootstrapper, EOS has no
 * anti-cheat client and the game refuses online mode.  On Linux EAC copies
 * the environment the process was started with, which still holds
 * WINELOADERNOEXEC=1 from Wine's own loader exec; FreeBSD's environ no
 * longer does (Wine unsetenv()s it), so add it back.  The caller also
 * applies the RLIMIT_DATA that the skipped exec would have set. */
static char *const *with_standin(char *const envp[])
{
    static char entry[PATH_MAX + 4096];
    static char noexec[] = "WINELOADERNOEXEC=1";
    static char memfds[4096] = "EAC_STANDIN_MEMFDS=";   /* PLAN 88: memfd names across the exec */
    static char debug[4096];                              /* PLAN 95: WINEDEBUG kept for the log */
    int have_memfds = 0, have_debug = 0;
    Dl_info info;
    const char *old = NULL;
    char dir[PATH_MAX], *slash, **out;
    size_t n = 0, i, j = 0;
    int have_preload = 0;

    if (!dladdr((void *)with_standin, &info) || !info.dli_fname) return envp;
    snprintf(dir, sizeof(dir), "%s", info.dli_fname);
    if (!(slash = strrchr(dir, '/'))) return envp;
    *slash = 0;
    for (n = 0; envp && envp[n]; n++)
        if (!strncmp(envp[n], "LD_PRELOAD=", 11)) old = envp[n] + 11;
    if (old && strstr(old, "/eac-glibc/libc.so.6")) have_preload = 1;   /* already there */
    else snprintf(entry, sizeof(entry), "LD_PRELOAD=%s/libc.so.6%s%s", dir, old && *old ? ":" : "", old ? old : "");
    {
        /* the stand-in in this process knows the memfd names; the kernel
         * drops them and exec wipes our memory */
        char so[PATH_MAX];
        void *h;
        int (*memfd_env)(char *, size_t);
        snprintf(so, sizeof(so), "%s/libc.so.6", dir);
        if ((h = dlopen(so, RTLD_NOW | RTLD_NOLOAD)) &&
            (memfd_env = (int (*)(char *, size_t))dlsym(h, "eac_memfd_env")) &&
            memfd_env(memfds + 19, sizeof(memfds) - 19) > 0)
            have_memfds = 1;
    }
    {
        /* PLAN 95: which variables the game gets (names only: values can hold
         * account data).  HD2's game process logged nothing at all and showed
         * EAC's "must be launched from Steam": its environment differed from
         * NIGHTREIGN's.  Steam's and Wine's own variables are what games and
         * EAC's client look at. */
        static const char *watch[] = { "WINEDEBUG", "WINEPREFIX", "WINEDLLOVERRIDES", "SteamAppId", "SteamGameId",
                                       "SteamClientLaunch", "SteamEnv", "STEAM_COMPAT_DATA_PATH",
                                       "STEAM_COMPAT_CLIENT_INSTALL_PATH", "STEAM_COMPAT_APP_ID", "SteamOverlayGameId",
                                       "PROTON_EAC_RUNTIME", "HEARTH_STEAMCLIENT_LINK", "LD_PRELOAD", "HOME",
                                       "WINE_EOS_HOLD_E08", NULL };   /* PLAN 105 */
        char have[1024] = "", miss[1024] = "";
        size_t w, hl = 0, ml = 0;
        for (w = 0; watch[w]; w++)
        {
            size_t kl = strlen(watch[w]);
            int found = 0;
            for (i = 0; envp && envp[i] && !found; i++)
                if (!strncmp(envp[i], watch[w], kl) && envp[i][kl] == '=') found = 1;
            if (found) hl += snprintf(have + hl, sizeof(have) - hl, " %s", watch[w]);
            else ml += snprintf(miss + ml, sizeof(miss) - ml, " %s", watch[w]);
            if (hl >= sizeof(have) || ml >= sizeof(miss)) break;
        }
        fprintf(stderr, "eac-netfix: game environment: %zu variables; present:%s; missing:%s\n", n, have, miss);
        /* PLAN 99: HD2's game process logs no Wine lines at all.  The
         * WINEDEBUG value (debug channel names only) the game gets, against
         * ours, and what fd 2 is at the exec. */
        {
            const char *mine = getenv("WINEDEBUG"), *theirs = NULL;
            struct stat st;
            char fdl[64] = "?";
            for (i = 0; envp && envp[i]; i++)
                if (!strncmp(envp[i], "WINEDEBUG=", 10)) theirs = envp[i] + 10;
            if (!fstat(2, &st))
                snprintf(fdl, sizeof(fdl), "%s ino %lu", S_ISREG(st.st_mode) ? "file" : S_ISFIFO(st.st_mode) ? "pipe" :
                         S_ISCHR(st.st_mode) ? "char device" : S_ISSOCK(st.st_mode) ? "socket" : "other", (unsigned long)st.st_ino);
            fprintf(stderr, "eac-netfix: game WINEDEBUG %s %.200s (ours %.200s); fd 2 is a %s\n",
                    theirs && mine && !strcmp(theirs, mine) ? "same:" : "DIFFERENT:", theirs ? theirs : "(none)",
                    mine ? mine : "(none)", fdl);
        }
        /* our debug log only: keep WINEDEBUG if the exec dropped it */
        if (strstr(miss, " WINEDEBUG") && getenv("WINEDEBUG"))
        {
            snprintf(debug, sizeof(debug), "WINEDEBUG=%s", getenv("WINEDEBUG"));
            have_debug = 1;
        }
        /* PLAN 100: HD2's EAC module sets WINEDEBUG=-all before it starts the
         * game, so its game process logs nothing.  Opt-in for debug runs
         * (Hearth's "Start with anti-cheat logging"): EAC_NETFIX_WINEDEBUG
         * replaces the game's WINEDEBUG.  Logging only. */
        if (getenv("EAC_NETFIX_WINEDEBUG") && *getenv("EAC_NETFIX_WINEDEBUG"))
        {
            snprintf(debug, sizeof(debug), "WINEDEBUG=%s", getenv("EAC_NETFIX_WINEDEBUG"));
            have_debug = 2;
            fprintf(stderr, "eac-netfix: game WINEDEBUG set from EAC_NETFIX_WINEDEBUG (debug run)\n");
        }
    }
    if (!(out = calloc(n + 5, sizeof(*out)))) return envp;
    if (!have_preload) out[j++] = entry;
    out[j++] = noexec;
    if (have_memfds) out[j++] = memfds;
    if (have_debug) out[j++] = debug;
    for (i = 0; i < n; i++)
    {
        if (!have_preload && !strncmp(envp[i], "LD_PRELOAD=", 11)) continue;
        if (!strncmp(envp[i], "WINELOADERNOEXEC=", 17)) continue;
        if (!strncmp(envp[i], "EAC_STANDIN_MEMFDS=", 19)) continue;
        if (have_debug == 2 && !strncmp(envp[i], "WINEDEBUG=", 10)) continue;
        out[j++] = envp[i];
    }
    out[j] = NULL;
    fprintf(stderr, "eac-netfix: re-exec of our own binary: %s %s%s%s\n", have_preload ? "(stand-in already preloaded)" : entry, noexec,
            have_memfds ? " " : "", have_memfds ? memfds : "");
    return out;
}

/* What Wine's FreeBSD pre_exec() does before its loader exec (dlls/ntdll/
 * unix/loader.c): a 32 MB data limit, so the data segment does not claim
 * the low address space Wine reserves for Windows.  Inherited by the exec;
 * only the forked child that execs is affected. */
#include <sys/resource.h>
static void wine_pre_exec_limits(void)
{
    struct rlimit rl = { 0x02000000, 0x02000000 };
    setrlimit(RLIMIT_DATA, &rl);
}

EXPORT int eac_execve(const char *path, char *const argv[], char *const envp[])
{
    static execve_fn next;
    if (!next && !(next = (execve_fn)next_sym("execve"))) { errno = 38; return -1; }   /* Linux ENOSYS */
    if (!is_own_exe(path, -1)) return next(path, argv, envp);
    wine_pre_exec_limits();
    return next(path, argv, with_standin(envp));
}

EXPORT int eac_execv(const char *path, char *const argv[])
{
    return eac_execve(path, argv, environ);
}

EXPORT int eac_execvp(const char *file, char *const argv[])
{
    static int (*next)(const char *, char *const[]);
    /* a name with a slash is a path: same as execv; else search PATH as usual */
    if (strchr(file, '/')) return eac_execve(file, argv, environ);
    if (!next && !(next = (int (*)(const char *, char *const[]))next_sym("execvp"))) { errno = 38; return -1; }   /* Linux ENOSYS */
    return next(file, argv);
}

EXPORT int eac_fexecve(int fd, char *const argv[], char *const envp[])
{
    static fexecve_fn next;
    if (!next && !(next = (fexecve_fn)next_sym("fexecve"))) { errno = 38; return -1; }   /* Linux ENOSYS */
    if (!is_own_exe(NULL, fd)) return next(fd, argv, envp);
    wine_pre_exec_limits();
    return next(fd, argv, with_standin(envp));
}
