/* Test (PLAN 93): ntdll's +seh "eos image" diagnostic reports bytes of the
 * EOS SDK image that differ from its file (relocations and IAT masked).
 * Put any native x64 DLL next to the exe as eossdk-win64-shipping.dll (the
 * diagnostic matches that name), then run with the EAC stand-in active:
 *   WINE_HACK_NATIVE_SYSCALLS=1 WINEDEBUG=+seh wine eos_image_diff.exe 2>&1 | grep 'eos image'
 * The program flips one byte at the start of the DLL's .text and loads
 * another DLL (the trigger).  Want: "eos image: .text 1 of N bytes differ"
 * and "1 bytes differ in all". */
#include <windows.h>
#include <stdio.h>

int main(void)
{
    HMODULE h = LoadLibraryA("eossdk-win64-shipping.dll");
    IMAGE_NT_HEADERS *nt;
    IMAGE_SECTION_HEADER *sec;
    unsigned char *p = NULL;
    DWORD old, i;

    if (!h) { printf("LoadLibrary failed %lu\n", GetLastError()); return 2; }
    LoadLibraryA("version.dll");                    /* trigger: baseline (want no diff) */
    nt = (IMAGE_NT_HEADERS *)((char *)h + ((IMAGE_DOS_HEADER *)h)->e_lfanew);
    sec = IMAGE_FIRST_SECTION(nt);
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++)
        if (!memcmp(sec[i].Name, ".text", 5)) p = (unsigned char *)h + sec[i].VirtualAddress + 0x10;
    if (!p) { puts("no .text"); return 2; }
    VirtualProtect(p, 1, PAGE_EXECUTE_READWRITE, &old);
    *p ^= 0xff;                                     /* what an in-memory patch would do */
    VirtualProtect(p, 1, old, &old);
    LoadLibraryA("dbghelp.dll");                    /* trigger: want 1 byte in .text */
    printf("flipped .text+0x10 of the module at %p\n", h);
    return 0;
}
