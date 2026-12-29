/* Test (PLAN 83): top-down allocations near the top of the address space.
 * On FreeBSD 15 mmap(MAP_FIXED|MAP_EXCL) over a used range fails with ENOMEM
 * (Linux: EEXIST, old FreeBSD: EINVAL).  Wine's try_map_free_area() only steps
 * past a busy slot on EEXIST, so before package _42 it gave up and logged
 *   err:virtual:try_map_free_area mmap() error Cannot allocate memory
 * (seen in NIGHTREIGN at start).  This reserves 256 x 1 MiB with MEM_TOP_DOWN,
 * which walks down from the top of user space through Wine's and the host's
 * own mappings (main thread stack at 0x7fffffbb0000...).
 * Run: WINEDEBUG=err+virtual wine topdown_alloc.exe 2>&1 | grep -c try_map_free_area
 *   want: PASS and 0 such lines.  Package _41: PASS but 273 such lines (each
 *   busy slot ends that search; Wine finds space by a slower fallback). */
#include <windows.h>
#include <stdio.h>

int main(void)
{
    void *p, *lowest = (void *)~(ULONG_PTR)0, *highest = NULL;
    int i, ok = 0;

    for (i = 0; i < 256; i++)
    {
        p = VirtualAlloc(NULL, 1 << 20, MEM_RESERVE | MEM_TOP_DOWN, PAGE_NOACCESS);
        if (!p) { printf("allocation %d failed, error %lu\n", i, GetLastError()); break; }
        ok++;
        if (p < lowest) lowest = p;
        if (p > highest) highest = p;
    }
    printf("%d of 256 top-down reservations, %p .. %p\n", ok, lowest, highest);
    puts(ok == 256 ? "PASS" : "FAIL");
    return ok != 256;
}
