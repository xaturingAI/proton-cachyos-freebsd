# proton-cachyos Windows-side regression tests

Small Windows programs run under Wine. Build them from the port's Wine work
tree (WRKDIRPREFIX=~/src/work-full), with the port's `.bin` (clang19/lld-link19)
first in PATH:

    B=~/src/work-full$PWD/work; W=$B/wine-cachyos-*; X=x86_64-windows
    cd $W && PATH=$B/.bin:$PATH tools/winegcc/winegcc -b x86_64-windows \
      --winebuild tools/winebuild/winebuild -Iinclude -mconsole -nodefaultlibs \
      -o /tmp/t.exe <test>.c -Ldlls/winecrt0/$X -Ldlls/ucrtbase/$X \
      -Ldlls/kernel32/$X -Ldlls/ntdll/$X -Ldlls/ole32/$X -Ldlls/uuid/$X \
      -lwinecrt0 -lucrtbase -lkernel32 -lntdll -lole32 -luuid

Run with a throwaway prefix: `WINEPREFIX=/tmp/pfx DISPLAY=:0 <wine> /tmp/t.exe`
(installed: /usr/local/proton-cachyos/files/bin/wine; patched tree: `$W/wine`).

| Test | Checks | Before fix | After fix |
|---|---|---|---|
| d3dkmt_queryregistry.c | KMTQAITYPE_QUERYREGISTRY (type 48) answered like Windows (PLAN 35/36) | FAIL x4 (0xc0000002) | PASS |
| audio_driver_pick.c | mmdevapi picks `pulse` when a server is up (run with WINEDEBUG=+mmdevapi); OSS with `PULSE_SERVER=unix:/nonexistent` | `oss` | `pulse`; fallback `oss` |
| job_kill_on_close_self.c | a process closing the last handle of its own kill-on-close job dies, wineserver survives (PLAN 37) | wineserver SIGSEGV in close_handle | PASS |
