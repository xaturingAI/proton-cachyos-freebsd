/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * winesud.h - userland interface of /dev/winesud ("Wine Syscall User
 *             Dispatch"), a FreeBSD stand-in for Linux's
 *             prctl(PR_SET_SYSCALL_USER_DISPATCH).
 *
 * Included by: winesud.c (the kernel module), tests/winesud_test.c, and
 * copied (same numbers, same layout) into Wine's
 * dlls/ntdll/unix/signal_x86_64.c by the proton-cachyos port patch.
 * If you change anything here, change it there too.
 *
 * WHY THIS EXISTS
 *
 * Windows programs talk to the Windows kernel with the x86 `syscall`
 * instruction and a Windows syscall number in %eax.  Wine normally avoids
 * real `syscall` instructions in Windows code, but anti-cheat and DRM
 * often carry their own copy of the instruction.  On FreeBSD such an
 * instruction lands in the FreeBSD kernel, which reads %eax as a FreeBSD
 * syscall number: unused numbers kill the game with SIGSYS, used numbers
 * silently run the wrong FreeBSD syscall (Windows NtClose = 0x0f would run
 * FreeBSD chmod).  With this module, such syscalls are not run at all; the
 * thread gets SIGSYS with every register unchanged, and Wine's SIGSYS
 * handler performs the Windows syscall instead.
 *
 * HOW A THREAD USES IT
 *
 *   fd = open("/dev/winesud", O_RDWR);
 *   struct winesud_args a = { .selector = (uintptr_t)&my_byte,
 *                             .nranges = 2, .ranges = { {libc,len}, ... } };
 *   ioctl(fd, WINESUD_IOC_ON, &a);       // this thread only
 *   close(fd);                           // the setting stays
 *
 * After that, for every syscall made by THIS thread the kernel decides:
 *
 *   1. instruction is inside one of `ranges`         -> run normally
 *   2. instruction is in the signal-return trampoline -> run normally
 *      (FreeBSD's shared page; added by the kernel, Wine need not list it)
 *   3. selector != 0 and the byte at `selector` is
 *      WINESUD_SELECTOR_ALLOW                         -> run normally
 *   4. otherwise                                      -> do NOT run it;
 *      send SIGSYS with si_code = WINESUD_SI_CODE, si_addr = address of the
 *      `syscall` instruction, si_trapno = the number that was in %eax.
 *
 * Wine flips the selector byte itself: ALLOW while it runs its own (unix)
 * code, BLOCK while Windows code runs.  Same contract as Linux.
 */

#ifndef _WINESUD_H_
#define _WINESUD_H_

#include <sys/types.h>
#include <sys/ioccom.h>

/* Bumped on any incompatible change; read with WINESUD_IOC_VERSION. */
#define WINESUD_VERSION		1

/* How many always-allowed code ranges one thread can register. */
#define WINESUD_MAX_RANGES	8

/* Values of the selector byte (identical to Linux's SYSCALL_DISPATCH_FILTER_*). */
#define WINESUD_SELECTOR_ALLOW	0
#define WINESUD_SELECTOR_BLOCK	1

/*
 * si_code of the SIGSYS the module sends.  Same value as Linux's
 * SYS_USER_DISPATCH, and different from the SIGSYS FreeBSD itself sends
 * for an unknown syscall number, so a handler can tell the two apart.
 */
#define WINESUD_SI_CODE		2

/* One always-allowed address range [start, start + len). */
struct winesud_range {
	uint64_t	start;
	uint64_t	len;
};

/* Argument of WINESUD_IOC_ON. */
struct winesud_args {
	uint64_t		selector;	/* user address of the selector
						 * byte, or 0 = no selector
						 * (block everything outside
						 * the ranges) */
	uint32_t		nranges;	/* used entries of ranges[] */
	uint32_t		flags;		/* must be 0 */
	struct winesud_range	ranges[WINESUD_MAX_RANGES];
};

/* Turn dispatch on (or update it) for the calling thread. */
#define WINESUD_IOC_ON		_IOW('W', 1, struct winesud_args)
/* Turn dispatch off for the calling thread. */
#define WINESUD_IOC_OFF		_IO('W', 2)
/* Returns WINESUD_VERSION. */
#define WINESUD_IOC_VERSION	_IOR('W', 3, uint32_t)

#endif /* !_WINESUD_H_ */
