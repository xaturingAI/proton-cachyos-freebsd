/* Test for procvm_linux.ko (PLAN 82): a static Linux program (raw syscalls,
 * no libc) calls process_vm_readv (Linux syscall 310) on itself under the
 * Linuxulator.  Before: ENOSYS (linux64 stub).  Needs procvm + procvm_linux.
 *   cc -target x86_64-unknown-linux-gnu -static -nostdlib -fno-stack-protector \
 *      -mstackrealign -mno-sse -O1 -fuse-ld=lld -o lpv linux_procvm_readv.c
 *   brandelf -t Linux lpv && ./lpv          (exit 0 = PASS) */
typedef unsigned long u64;
struct iov { void *b; u64 l; };
static long sc(long n, long a, long b, long c, long d, long e, long f)
{ long r; register long r10 __asm__("r10") = d, r8 __asm__("r8") = e, r9 __asm__("r9") = f;
  __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory"); return r; }
static void out(const char *s) { long n = 0; while (s[n]) n++; sc(1, 1, (long)s, n, 0, 0, 0); }
static char src[] = "linux-process_vm_readv-ok";
static char dst[32];
void _start(void)
{
    long pid = sc(39, 0, 0, 0, 0, 0, 0);
    struct iov l = { dst, sizeof(src) }, r = { src, sizeof(src) };
    long n = sc(310, pid, (long)&l, 1, (long)&r, 1, 0);
    if (n == (long)sizeof(src)) { out("310 returned the right count, data: "); out(dst); out("\n"); }
    else if (n == -38) out("310: ENOSYS (still the Linuxulator stub)\n");
    else out("310: unexpected result\n");
    sc(60, n == (long)sizeof(src) ? 0 : 1, 0, 0, 0, 0, 0);
}
