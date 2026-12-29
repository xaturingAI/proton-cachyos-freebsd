/* Test (PLAN 82): ReadProcessMemory / WriteProcessMemory on another Wine
 * process.  wineserver serves these; with procvm.ko loaded it uses the
 * procvm_readv/writev syscalls (ktrace wineserver: calls to the procvm
 * numbers), without it /proc/<pid>/mem.  Same result either way:
 *  - read 4 KiB of the child's image (the "MZ" header) 2000 times,
 *    timed (procvm should be faster than open+pread+close);
 *  - write a value into the child and read it back;
 *  - reading an unmapped address fails (ERROR_PARTIAL_COPY / NOACCESS).
 * Build: see README.md; run: wine read_process_memory.exe */
#include <windows.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    char cmd[MAX_PATH + 16], buf[4096];
    LARGE_INTEGER f, t0, t1;
    SIZE_T n = 0;
    DWORD value = 0x5eed1234, back = 0;
    void *base = GetModuleHandleA(NULL);   /* the image base: same exe, same address in the child */
    void *scratch;
    BOOL ok = TRUE, r;
    int i;

    if (argc > 1) { Sleep(INFINITE); return 0; }   /* child: just stay alive */

    snprintf(cmd, sizeof(cmd), "\"%s\" child", argv[0]);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { printf("CreateProcess failed %lu\n", GetLastError()); return 2; }
    Sleep(500);

    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    for (i = 0; i < 2000; i++)
        if (!ReadProcessMemory(pi.hProcess, base, buf, sizeof(buf), &n) || n != sizeof(buf)) { ok = FALSE; break; }
    QueryPerformanceCounter(&t1);
    printf("read 2000 x 4 KiB: %s, header \"%c%c\", %.1f us per read\n", ok ? "ok" : "FAILED",
           buf[0], buf[1], (t1.QuadPart - t0.QuadPart) * 1e6 / f.QuadPart / 2000);
    ok &= buf[0] == 'M' && buf[1] == 'Z';

    scratch = VirtualAllocEx(pi.hProcess, NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    r = scratch && WriteProcessMemory(pi.hProcess, scratch, &value, sizeof(value), &n)
        && ReadProcessMemory(pi.hProcess, scratch, &back, sizeof(back), &n);
    printf("write + read back: %s, value %#lx (want 0x5eed1234)\n", r ? "ok" : "FAILED", back);
    ok &= r && back == value;

    r = ReadProcessMemory(pi.hProcess, (void *)0x10, buf, 16, &n);
    printf("read of unmapped address: %s, error %lu (want failure)\n", r ? "succeeded" : "failed", r ? 0 : GetLastError());
    ok &= !r;

    TerminateProcess(pi.hProcess, 0);
    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
