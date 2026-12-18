/* Regression test for files/patch-dlls_win32u_d3dkmt.c (PLAN.md 35).
 * Asks win32u for KMTQAITYPE_QUERYREGISTRY like NVIDIA's NGX loader does.
 * Unpatched Wine returns STATUS_NOT_IMPLEMENTED (0xc0000002); FFXIV's NGX
 * code then recursed until its main thread overflowed the stack.
 * Exit code 0 = pass. Build: see tests/README or PLAN.md 35. */
#include <windows.h>
#include <stdio.h>
#include <stddef.h>

typedef UINT D3DKMT_HANDLE;
typedef struct { WCHAR DeviceName[32]; D3DKMT_HANDLE hAdapter; LUID AdapterLuid; UINT VidPnSourceId; } OPENGDI;
typedef struct { D3DKMT_HANDLE hAdapter; int Type; void *pPrivateDriverData; UINT PrivateDriverDataSize; } QAI;
typedef struct {
    int QueryType; UINT QueryFlags; WCHAR ValueName[MAX_PATH]; ULONG ValueType;
    ULONG PhysicalAdapterIndex; ULONG OutputValueSize; int Status;
    union { DWORD OutputDword; UINT64 OutputQword; WCHAR OutputString[1]; BYTE OutputBinary[1]; };
} QRI;
#define KMTQAITYPE_QUERYREGISTRY 48

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); } else printf("ok: " __VA_ARGS__); } while (0)

int main(void)
{
    HMODULE gdi = LoadLibraryA("gdi32.dll");
    LONG (WINAPI *open_gdi)(OPENGDI *) = (void *)GetProcAddress(gdi, "D3DKMTOpenAdapterFromGdiDisplayName");
    LONG (WINAPI *query)(QAI *) = (void *)GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
    BYTE buf[sizeof(QRI) + 512];
    QRI *info = (QRI *)buf;
    OPENGDI og = {0};
    QAI q;
    LONG st;

    lstrcpyW(og.DeviceName, L"\\\\.\\DISPLAY1");
    st = open_gdi(&og);
    if (st) { printf("FAIL: open adapter %#lx\n", st); return 2; }

    /* 1. driver store path, big enough buffer */
    memset(buf, 0, sizeof(buf));
    info->QueryType = 2; /* DRIVERSTOREPATH */
    info->OutputValueSize = sizeof(buf) - offsetof(QRI, OutputDword);
    q.hAdapter = og.hAdapter; q.Type = KMTQAITYPE_QUERYREGISTRY;
    q.pPrivateDriverData = buf; q.PrivateDriverDataSize = sizeof(buf);
    st = query(&q);
    CHECK(st == 0, "DRIVERSTOREPATH returns STATUS_SUCCESS (got %#lx)\n", st);
    CHECK(st == 0 && info->Status == 0, "DRIVERSTOREPATH status SUCCESS (got %d)\n", info->Status);
    if (st == 0 && info->Status == 0) printf("   path: %ls (%lu bytes)\n", info->OutputString, info->OutputValueSize);

    /* 2. same query, output too small: BUFFER_OVERFLOW with the needed size */
    memset(buf, 0, sizeof(buf));
    info->QueryType = 2; info->OutputValueSize = 4;
    st = query(&q);
    CHECK(st == 0 && info->Status == 1 && info->OutputValueSize > 4,
          "small buffer gives BUFFER_OVERFLOW + size (st %#lx status %d size %lu)\n", st, info->Status, info->OutputValueSize);

    /* 3. unknown adapter-key value: Windows-style FAIL, not an NTSTATUS error */
    memset(buf, 0, sizeof(buf));
    info->QueryType = 1; lstrcpyW(info->ValueName, L"NGXCore");
    info->OutputValueSize = 256;
    st = query(&q);
    CHECK(st == 0 && info->Status == 2, "unknown value gives status FAIL (st %#lx status %d)\n", st, info->Status);

    /* 4. truncated struct is rejected */
    q.PrivateDriverDataSize = 16;
    st = query(&q);
    CHECK(st != 0, "short buffer rejected (got %#lx)\n", st);

    printf(fails ? "RESULT: FAIL (%d)\n" : "RESULT: PASS\n", fails);
    return fails ? 1 : 0;
}
