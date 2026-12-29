#!/usr/bin/env python3
# Hearth PLAN 135: the network as a Linux program sees it.
# Run as a Linux program (Steam runtime chroot, scripts/eac-tests.sh):
# every check must PASS with the PLAN 135 modules (linsysfs, linprocfs,
# fdescfs, linux64) and FAILs on stock FreeBSD 15.1.
#   1-2   /sys/class/net/<if>/operstate, carrier
#   3-7   /proc/net/tcp, tcp6, udp, udp6, unix: our socket listed, inode
#         column = readlink(/proc/self/fd/N) "socket:[inode]"
#   8-9   /proc/net/if_inet6 (::1 on loopback), /proc/net/arp header
#   10    getsockopt TCP_INFO (Linux layout, state ESTABLISHED, 248 bytes)
#   11    IP_MTU_DISCOVER set/get on UDP and TCP
#   12-13 IP_PKTINFO: setsockopt, recvmsg ancillary data, sendmsg source
#   14    SO_PRIORITY: 0..6 accepted, 7 refused (EPERM) for a normal user
import errno, os, signal, socket, struct, tempfile

signal.alarm(30)
def out(i, ok, msg): print(f"{i}: {'PASS' if ok else 'FAIL'}  {msg}", flush=True)
def check(i, f):
    try: f()
    except Exception as e: out(i, False, f"{type(e).__name__}: {e}")

def ino_of(sock):
    link = os.readlink(f"/proc/self/fd/{sock.fileno()}")
    return link, (int(link[8:-1]) if link.startswith("socket:[") else None)

def find_inode(path, ino):
    with open(path) as f:
        lines = f.read().splitlines()
    for ln in lines[1:]:
        if str(ino) in ln.split():
            return ln
    return None

# 1-2 operstate / carrier
def t1():
    names = sorted(os.listdir("/sys/class/net"))
    vals = {n: open(f"/sys/class/net/{n}/operstate").read().strip() for n in names}
    ok = vals.get("lo") == "unknown" and all(v in ("up", "down", "unknown") for v in vals.values()) \
        and "up" in vals.values()
    out(1, ok, f"operstate {vals} (want lo unknown, one up)")
check(1, t1)
def t2():
    r = {}
    for n in sorted(os.listdir("/sys/class/net")):
        try: r[n] = open(f"/sys/class/net/{n}/carrier").read().strip()
        except OSError as e: r[n] = errno.errorcode[e.errno]
    up = [n for n in r if open(f"/sys/class/net/{n}/operstate").read().strip() == "up"]
    out(2, bool(up) and all(r[n] == "1" for n in up) and r.get("lo") == "1",
        f"carrier {r} (want 1 on lo and up links)")
check(2, t2)

# 3 tcp
def t3():
    s = socket.socket(); s.bind(("127.0.0.1", 0)); s.listen(4)
    port = s.getsockname()[1]
    link, ino = ino_of(s)
    ln = find_inode("/proc/net/tcp", ino) if ino else None
    want = f"0100007F:{port:04X}"
    out(3, ln is not None and want in ln and ln.split()[3] == "0A",
        f"readlink {link!r}; tcp line {ln.strip() if ln else None!r} (want {want} st 0A)")
check(3, t3)
# 4 tcp6
def t4():
    s = socket.socket(socket.AF_INET6); s.bind(("::1", 0)); s.listen(4)
    port = s.getsockname()[1]
    link, ino = ino_of(s)
    ln = find_inode("/proc/net/tcp6", ino) if ino else None
    want = f"00000000000000000000000001000000:{port:04X}"
    out(4, ln is not None and want in ln, f"tcp6 line {ln.strip() if ln else None!r} (want {want})")
check(4, t4)
# 5 udp
def t5():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    link, ino = ino_of(s)
    ln = find_inode("/proc/net/udp", ino) if ino else None
    want = f"0100007F:{port:04X}"
    out(5, ln is not None and want in ln and ln.split()[3] == "07",
        f"udp line {ln.strip() if ln else None!r} (want {want} st 07)")
check(5, t5)
# 6 udp6
def t6():
    s = socket.socket(socket.AF_INET6, socket.SOCK_DGRAM); s.bind(("::1", 0))
    port = s.getsockname()[1]
    link, ino = ino_of(s)
    ln = find_inode("/proc/net/udp6", ino) if ino else None
    out(6, ln is not None and f":{port:04X}" in ln, f"udp6 line {ln.strip() if ln else None!r}")
check(6, t6)
# 7 unix
def t7():
    d = tempfile.mkdtemp(); path = os.path.join(d, "hearth.sock")
    s = socket.socket(socket.AF_UNIX); s.bind(path); s.listen(1)
    link, ino = ino_of(s)
    ln = find_inode("/proc/net/unix", ino) if ino else None
    f = ln.split() if ln else []
    out(7, ln is not None and ln.rstrip().endswith("hearth.sock") and f[3] == "00010000" and f[4] == "0001",
        f"unix line {ln.strip() if ln else None!r} (want flags 00010000 type 0001 path)")
    s.close(); os.unlink(path); os.rmdir(d)
check(7, t7)
# 8 if_inet6
def t8():
    txt = open("/proc/net/if_inet6").read()
    ln = [l for l in txt.splitlines() if l.startswith("0" * 31 + "1")]
    out(8, bool(ln) and ln[0].split()[3] == "10" and ln[0].split()[5] == "lo",
        f"::1 line {ln[0] if ln else None!r} (want scope 10, dev lo)")
check(8, t8)
# 9 arp
def t9():
    hdr = open("/proc/net/arp").readline()
    out(9, hdr.startswith("IP address       HW type     Flags       HW address"), f"header {hdr.strip()!r}")
check(9, t9)
# 10 TCP_INFO
def t10():
    srv = socket.socket(); srv.bind(("127.0.0.1", 0)); srv.listen(1)
    c = socket.create_connection(srv.getsockname()); a, _ = srv.accept()
    raw = c.getsockopt(socket.IPPROTO_TCP, 11, 512)
    st = raw[0] if raw else None
    rto, = struct.unpack_from("I", raw, 8) if len(raw) >= 12 else (0,)
    cwnd, = struct.unpack_from("I", raw, 80) if len(raw) >= 84 else (0,)
    out(10, len(raw) == 248 and st == 1 and rto > 0 and 1 <= cwnd < 1000,
        f"len {len(raw)} state {st} rto {rto} cwnd {cwnd} segs (want 248, 1, >0, segments)")
check(10, t10)
# 11 IP_MTU_DISCOVER
def t11():
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    u.setsockopt(0, 10, 2); g1 = u.getsockopt(0, 10)
    u.setsockopt(0, 10, 1); g2 = u.getsockopt(0, 10)
    t = socket.socket(); t.setsockopt(0, 10, 2); g3 = t.getsockopt(0, 10)
    try: u.setsockopt(0, 10, 9); bad = "accepted"
    except OSError as e: bad = errno.errorcode[e.errno]
    out(11, (g1, g2, g3, bad) == (2, 1, 1, "EINVAL"),
        f"udp DO->{g1} WANT->{g2}, tcp->{g3}, 9->{bad} (want 2, 1, 1, EINVAL)")
check(11, t11)
# 12-13 IP_PKTINFO
def t12():
    r = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); r.bind(("127.0.0.1", 0))
    r.setsockopt(0, 8, 1); on = r.getsockopt(0, 8)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.sendto(b"hi", r.getsockname())
    data, anc, flags, addr = r.recvmsg(16, socket.CMSG_SPACE(12))
    pi = [d for lvl, typ, d in anc if (lvl, typ) == (0, 8)]
    lo = socket.if_nametoindex("lo")
    if pi:
        idx, spec, dst = struct.unpack("i4s4s", pi[0][:12])
        ok = on == 1 and idx == lo and socket.inet_ntoa(dst) == "127.0.0.1"
        msg = f"get {on}, pktinfo ifindex {idx} (lo {lo}) spec {socket.inet_ntoa(spec)} addr {socket.inet_ntoa(dst)}"
    else:
        ok, msg = False, f"get {on}, ancillary {anc}"
    out(12, ok, msg)
    # send with IP_PKTINFO naming the source address
    pkt = struct.pack("i4s4s", 0, socket.inet_aton("127.0.0.1"), socket.inet_aton("0.0.0.0"))
    s2 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    n = s2.sendmsg([b"src"], [(0, 8, pkt)], 0, r.getsockname())
    data, src = r.recvfrom(16)
    out(13, n == 3 and data == b"src" and src[0] == "127.0.0.1", f"sendmsg {n}, got {data!r} from {src}")
check(12, t12)
# 14 SO_PRIORITY
def t14():
    s = socket.socket(socket.AF_UNIX)
    s.setsockopt(socket.SOL_SOCKET, 12, 6); g = s.getsockopt(socket.SOL_SOCKET, 12)
    try: s.setsockopt(socket.SOL_SOCKET, 12, 7); hi = "accepted"
    except OSError as e: hi = errno.errorcode[e.errno]
    want = "accepted" if os.geteuid() == 0 else "EPERM"
    out(14, hi == want and g == 0, f"set 6 ok, get {g}, set 7 -> {hi} (want get 0, {want})")
check(14, t14)
