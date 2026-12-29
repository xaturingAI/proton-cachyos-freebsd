/*
 * noreplace-preload.c: userland stand-in for Linux MAP_FIXED_NOREPLACE on a
 * FreeBSD kernel that lacks it (Hearth PLAN 114, version 66 reference run).
 *
 * Stock FreeBSD's Linuxulator drops MAP_FIXED_NOREPLACE (0x100000) and treats
 * the address as a hint: if the range is busy, the mapping lands somewhere
 * else instead of failing with EEXIST. Wine's 32-bit reserve_area() keeps
 * such misplaced regions above the user limit, fills the whole 4 GB space,
 * and then cannot even posix_spawn wineserver ("could not exec wineserver").
 *
 * Loaded with LD_PRELOAD inside the Steam Runtime chroot, this wraps mmap():
 * when NOREPLACE was asked and the kernel returned another address, it unmaps
 * that mapping and fails with EEXIST, which is what Linux does. On a free
 * range the Linuxulator already maps exactly at the address, so nothing
 * changes there. With kmod/kernel-patches/patch-linux-mmap-fixed-noreplace.diff
 * booted, the kernel answers correctly and this wrapper never acts.
 *
 * Built freestanding (no Linux headers or libc needed at build time); libc's
 * syscall() and __errno_location() are resolved by ld.so at run time.
 * Build: see build_preload in run.sh (one .so for x86_64, one for i386).
 */
#include <stddef.h>

#define MAP_FIXED_NOREPLACE 0x100000	/* Linux flag value (all arches) */
#define EEXIST 17			/* Linux errno value */
#define MAP_FAILED ((void *)-1)

#if defined(__x86_64__)
#define NR_MMAP   9			/* x86_64 mmap(addr, len, prot, flags, fd, off) */
#define NR_MUNMAP 11
#elif defined(__i386__)
#define NR_MMAP   192			/* i386 mmap2: offset is in 4096-byte pages */
#define NR_MUNMAP 91
#else
#error "x86_64 or i386 only"
#endif

extern long syscall(long number, ...);	/* glibc */
extern int *__errno_location(void);	/* glibc's errno */

typedef long long off64;

/* One place for every mmap entry point: do the real call, then give
 * NOREPLACE its Linux meaning if the kernel ignored it. */
static void *
noreplace_mmap(void *addr, size_t len, int prot, int flags, int fd, off64 off)
{
	void *p;

#if defined(__i386__)
	p = (void *)syscall(NR_MMAP, addr, len, prot, flags, fd,
	    (unsigned long)(off >> 12));
#else
	p = (void *)syscall(NR_MMAP, addr, len, prot, flags, fd, (long)off);
#endif
	if ((flags & MAP_FIXED_NOREPLACE) && p != MAP_FAILED && p != addr) {
		syscall(NR_MUNMAP, p, len);	/* undo the misplaced mapping */
		*__errno_location() = EEXIST;	/* the range was busy */
		return MAP_FAILED;
	}
	return p;
}

/* glibc exports both names; 32-bit Wine uses mmap64 (64-bit offsets). */
__attribute__((visibility("default"))) void *
mmap(void *addr, size_t len, int prot, int flags, int fd, long off)
{
	return noreplace_mmap(addr, len, prot, flags, fd, off);
}

__attribute__((visibility("default"))) void *
mmap64(void *addr, size_t len, int prot, int flags, int fd, off64 off)
{
	return noreplace_mmap(addr, len, prot, flags, fd, off);
}
