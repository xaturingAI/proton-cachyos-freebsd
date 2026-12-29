#!/usr/bin/env python3
"""eac_probe.py: where does Easy Anti-Cheat hook a running EOS game?

Read-only reference probe for PLAN 107 (proton-cachyos on FreeBSD).  On
FreeBSD, EOS asks EAC's in-game client with GetProcAddress(0xE08, "") and
nothing answers: EAC never changes kernel32, kernelbase, ntdll or EOS's
import table (PLAN 103/106).  This probe answers, on a Linux machine where
the same game works online under Valve's Proton, what EAC changed there.

Run it on Linux while the game sits in its main menu (EOS is up then):

    sudo python3 eac_probe.py              # finds the game by its EOS DLL
    sudo python3 eac_probe.py <pid>        # or name the Wine process
    sudo python3 eac_probe.py --out probe.txt

It only READS the game's memory (/proc/<pid>/mem, root because of
ptrace_scope) and the DLL files on disk; it writes nothing into the game.
For each of kernel32.dll, kernelbase.dll, ntdll.dll and the EOS SDK it
compares every executable section (and EOS's import table) with the file,
after applying the file's own base relocations, and prints each changed
range with the nearest exported function.  It also prints where EOS's
KERNEL32 GetProcAddress import points (which module, which export).

Python 3 standard library only.  On FreeBSD it reads the same files from
linprocfs (/compat/linux/proc), so both systems give reports in one format
to compare line by line.
"""
import os
import re
import struct
import sys

# /proc of Linux; on FreeBSD the same files come from linprocfs.
PROC = "/compat/linux/proc" if os.uname().sysname == "FreeBSD" else "/proc"
WATCH = ("kernel32.dll", "kernelbase.dll", "ntdll.dll", "eossdk-win64-shipping.dll")


def maps(pid):
    """[(start, end, perms, offset, path)] of /proc/<pid>/maps."""
    out = []
    with open(f"{PROC}/{pid}/maps") as f:
        for line in f:
            p = line.split(None, 5)
            if len(p) < 5:
                continue
            a, b = (int(x, 16) for x in p[0].split("-"))
            out.append((a, b, p[1], int(p[2], 16), p[5].strip() if len(p) > 5 else ""))
    return out


def find_game():
    """The Wine process that has the EOS SDK mapped."""
    for d in os.listdir(PROC):
        if not d.isdigit():
            continue
        try:
            with open(f"{PROC}/{d}/maps") as f:
                if "eossdk-win64-shipping.dll" in f.read().lower():
                    return int(d)
        except OSError:
            continue
    return None


class Mem:
    def __init__(self, pid):
        self.f = open(f"{PROC}/{pid}/mem", "rb", buffering=0)

    def read(self, addr, n):
        try:
            self.f.seek(addr)
            return self.f.read(n) or b""
        except OSError:
            return b""


def module_bases(pid):
    """{lower-case dll name: (base, file path)}: the mapping at file offset 0."""
    found = {}
    for a, _, _, off, path in maps(pid):
        name = os.path.basename(path).lower()
        if name in WATCH and off == 0 and name not in found:
            found[name] = (a, path)
    return found


def pe(buf):
    """Parsed PE headers of a file image: sections, image base, dirs."""
    lf = struct.unpack_from("<I", buf, 0x3C)[0]
    nsec = struct.unpack_from("<H", buf, lf + 6)[0]
    opt = lf + 24
    optsize = struct.unpack_from("<H", buf, lf + 20)[0]
    imagebase = struct.unpack_from("<Q", buf, opt + 24)[0]
    dirs = [struct.unpack_from("<II", buf, opt + 112 + 8 * i) for i in range(16)]
    secs = []
    for i in range(nsec):
        sh = opt + optsize + 40 * i
        name = buf[sh:sh + 8].rstrip(b"\0").decode("latin1")
        vsize, va, raw, ptr = struct.unpack_from("<IIII", buf, sh + 8)
        chars = struct.unpack_from("<I", buf, sh + 36)[0]
        secs.append((name, va, vsize, raw, ptr, chars))
    return imagebase, dirs, secs


def rva_to_off(secs, rva):
    for _, va, vsize, raw, ptr, _ in secs:
        if va <= rva < va + max(vsize, raw):
            return ptr + rva - va if rva - va < raw else None
    return None


def image_from_file(buf, base):
    """The file laid out at its RVAs, relocated to `base`, plus a mask of
    the bytes Wine's loader is expected to change (relocations)."""
    imagebase, dirs, secs = pe(buf)
    size = max(va + max(vs, raw) for _, va, vs, raw, _, _ in secs)
    img = bytearray(size)
    for _, va, vs, raw, ptr, _ in secs:
        img[va:va + raw] = buf[ptr:ptr + raw]
    delta = (base - imagebase) & 0xFFFFFFFFFFFFFFFF
    rrva, rsize = dirs[5]
    pos = rrva
    while delta and rsize and pos + 8 <= rrva + rsize:
        page, bsize = struct.unpack_from("<II", img, pos)
        if bsize < 8:
            break
        for e in range(pos + 8, pos + bsize, 2):
            ent = struct.unpack_from("<H", img, e)[0]
            kind, off = ent >> 12, page + (ent & 0xFFF)
            if kind == 10 and off + 8 <= size:
                v = struct.unpack_from("<Q", img, off)[0]
                struct.pack_into("<Q", img, off, (v + delta) & 0xFFFFFFFFFFFFFFFF)
            elif kind == 3 and off + 4 <= size:
                v = struct.unpack_from("<I", img, off)[0]
                struct.pack_into("<I", img, off, (v + delta) & 0xFFFFFFFF)
        pos += bsize
    return img, dirs, secs


def exports(img, dirs):
    """[(rva, name)] sorted, from the file image."""
    erva, esize = dirs[0]
    if not erva:
        return []
    n_names, f_rva, n_rva, o_rva = struct.unpack_from("<IIII", img, erva + 24)
    out = []
    for i in range(n_names):
        name_rva = struct.unpack_from("<I", img, n_rva + 4 * i)[0]
        ordinal = struct.unpack_from("<H", img, o_rva + 2 * i)[0]
        frva = struct.unpack_from("<I", img, f_rva + 4 * ordinal)[0]
        name = bytes(img[name_rva:img.index(b"\0", name_rva)]).decode("latin1")
        out.append((frva, name))
    return sorted(out)


def nearest(exps, rva):
    best = None
    for frva, name in exps:
        if frva <= rva:
            best = (frva, name)
        else:
            break
    return f"{best[1]}+{rva - best[0]:#x}" if best else "?"


def diff_module(mem, name, base, path, out):
    try:
        buf = open(path, "rb").read()
    except OSError as e:
        out(f"{name}: cannot read {path}: {e}")
        return None
    img, dirs, secs = image_from_file(buf, base)
    exps = exports(img, dirs)
    iat_rva, iat_size = dirs[12]
    total = 0
    for sname, va, vsize, raw, _, chars in secs:
        execute = chars & 0x20000000
        has_iat = iat_rva and va <= iat_rva < va + max(vsize, raw)
        if not execute and not has_iat:
            continue
        n = min(vsize, raw) if vsize else raw
        live = mem.read(base + va, n)
        if len(live) < n:
            out(f"{name} {sname}: only {len(live)} of {n} bytes readable")
            n = len(live)
        i = 0
        while i < n:
            if live[i] == img[va + i]:
                i += 1
                continue
            j = i
            while j < n and (live[j] != img[va + j] or j - i < 8) and j - i < 64:
                j += 1
            rva = va + i
            in_iat = iat_rva <= rva < iat_rva + iat_size
            if not in_iat:
                total += 1
                out(f"{name} {sname} +{rva:#x} ({nearest(exps, rva)}): file {img[rva:rva + (j - i)].hex(' ')}")
                out(f"{' ' * len(name)} {' ' * len(sname)}  {'':>10}  live {live[i:j].hex(' ')}")
            i = j
    out(f"{name}: {total} changed ranges outside the import table (base {base:#x})")
    return img, dirs, secs, exps


def eos_gpa_slot(mem, base, img, dirs):
    """Address and live value of EOS's KERNEL32 GetProcAddress import."""
    irva, _ = dirs[1]
    pos = irva
    while True:
        oft, _, _, name_rva, ft = struct.unpack_from("<IIIII", img, pos)
        if not name_rva:
            return None
        dll = bytes(img[name_rva:img.index(b"\0", name_rva)]).decode("latin1")
        if dll.lower() == "kernel32.dll":
            k = 0
            while True:
                t = struct.unpack_from("<Q", img, (oft or ft) + 8 * k)[0]
                if not t:
                    return None
                if not t >> 63:
                    fn_rva = (t & 0x7FFFFFFF) + 2
                    fn = bytes(img[fn_rva:img.index(b"\0", fn_rva)]).decode("latin1")
                    if fn == "GetProcAddress":
                        slot = base + ft + 8 * k
                        return slot, struct.unpack("<Q", mem.read(slot, 8).ljust(8, b"\0"))[0]
                k += 1
        pos += 20


def owner(pid, addr):
    for a, b, perms, off, path in maps(pid):
        if a <= addr < b:
            return f"{path or '[anon]'} ({perms}, +{addr - a + off:#x} into file)"
    return "unmapped"


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    outpath = None
    if "--out" in sys.argv:
        outpath = sys.argv[sys.argv.index("--out") + 1]
        args = [a for a in args if a != outpath]
    pid = int(args[0]) if args else find_game()
    if not pid:
        sys.exit("no process with the EOS SDK mapped; start the game to its menu first")
    lines = []

    def out(s):
        print(s)
        lines.append(s)

    out(f"eac_probe: pid {pid}, {os.uname().sysname} {os.uname().release}")
    try:
        with open(f"{PROC}/{pid}/cmdline", "rb") as f:
            out("cmdline: " + f.read().replace(b"\0", b" ").decode("latin1", "replace")[:200])
    except OSError:
        pass
    mem = Mem(pid)
    mods = module_bases(pid)
    out("modules: " + ", ".join(f"{n} {b:#x}" for n, (b, _) in sorted(mods.items())))
    parsed = {}
    for name in WATCH:
        if name in mods:
            base, path = mods[name]
            parsed[name] = diff_module(mem, name, base, path, out)
        else:
            out(f"{name}: not mapped from a file (path not in maps)")
    eos = parsed.get("eossdk-win64-shipping.dll")
    if eos:
        r = eos_gpa_slot(mem, mods["eossdk-win64-shipping.dll"][0], eos[0], eos[1])
        if r:
            slot, val = r
            out(f"EOS KERNEL32 GetProcAddress import slot {slot:#x} = {val:#x} -> {owner(pid, val)}")
            for name, (b, _) in mods.items():
                p = parsed.get(name)
                if p and b <= val < b + len(p[0]):
                    out(f"  = {name}!{nearest(p[3], val - b)}")
    # Linux objects EAC may hook (its own module is an anonymous/memfd mapping)
    out("executable mappings that are not files on disk (EAC's module, JIT):")
    for a, b, perms, off, path in maps(pid):
        if "x" in perms and (not path or path.startswith("/memfd:") or "(deleted)" in path):
            out(f"  {a:#x}-{b:#x} {perms} {path or '[anon]'}")
    if outpath:
        with open(outpath, "w") as f:
            f.write("\n".join(lines) + "\n")
        print(f"written to {outpath}")


if __name__ == "__main__":
    main()
