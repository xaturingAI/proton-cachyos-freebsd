/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * ntsync.h - the user <-> kernel interface of /dev/ntsync on FreeBSD.
 *
 * WHAT THIS FILE IS
 * -----------------
 * Wine (and Proton) can do Windows-style thread synchronization (events,
 * mutexes, semaphores, WaitForMultipleObjects) inside the kernel instead of
 * asking the wineserver process for every wait.  Linux provides this through
 * a character device, /dev/ntsync.  This header describes the exact same
 * interface so that an unmodified Wine, compiled on FreeBSD, can talk to our
 * FreeBSD driver (ntsync.c).
 *
 * WHO USES IT
 * -----------
 *   - ntsync.c (this kernel module) - implements every ioctl below.
 *   - tests/ntsync_test.c           - a small userland test program.
 *   - Wine itself does NOT include this file: it ships its own copy of the
 *     Linux header (dlls/ntdll/unix/ntsync_tmp.h).  The struct layouts and
 *     ioctl numbers here must therefore stay byte-for-byte identical to that
 *     file.  Because both are built with FreeBSD's <sys/ioccom.h> _IOW/_IOR
 *     macros, the resulting command numbers match automatically.
 *
 * HOW IT IS USED (big picture)
 * ----------------------------
 *   1. wineserver opens /dev/ntsync once            -> "device fd"
 *   2. wineserver creates objects with CREATE_* on the device fd; each call
 *      returns a NEW file descriptor that represents one object ("object fd").
 *   3. wineserver passes the device fd and object fds to the game processes
 *      over a unix socket (SCM_RIGHTS).
 *   4. A game thread calls WAIT_ANY / WAIT_ALL on the device fd, giving a
 *      list of object fds.  The kernel puts the thread to sleep until the
 *      wait is satisfied, then returns which object woke it.
 *   5. Other threads change object state with the per-object ioctls
 *      (SEM_RELEASE, MUTEX_UNLOCK, EVENT_SET, ...), which wakes waiters.
 */

#ifndef _NTSYNC_H_
#define _NTSYNC_H_

#include <sys/types.h>
#include <sys/ioccom.h>

/* Arguments for NTSYNC_IOC_CREATE_SEM and NTSYNC_IOC_SEM_READ. */
struct ntsync_sem_args {
	uint32_t count;		/* current count; > 0 means "signaled" */
	uint32_t max;		/* count may never go above this */
};

/* Arguments for NTSYNC_IOC_CREATE_MUTEX, _MUTEX_UNLOCK and _MUTEX_READ. */
struct ntsync_mutex_args {
	uint32_t owner;		/* Windows thread id of the owner, 0 = unowned */
	uint32_t count;		/* recursion count; 0 when unowned */
};

/* Arguments for NTSYNC_IOC_CREATE_EVENT and NTSYNC_IOC_EVENT_READ. */
struct ntsync_event_args {
	uint32_t manual;	/* 1 = manual-reset, 0 = auto-reset event */
	uint32_t signaled;	/* 1 = signaled */
};

/* Flag for ntsync_wait_args.flags: timeout is CLOCK_REALTIME, not MONOTONIC. */
#define NTSYNC_WAIT_REALTIME	0x1

/* Arguments for NTSYNC_IOC_WAIT_ANY and NTSYNC_IOC_WAIT_ALL. */
struct ntsync_wait_args {
	uint64_t timeout;	/* absolute time in ns; UINT64_MAX = forever */
	uint64_t objs;		/* user pointer to an array of uint32_t fds */
	uint32_t count;		/* number of fds in that array (<= 64) */
	uint32_t index;		/* OUT: which object satisfied the wait */
	uint32_t flags;		/* NTSYNC_WAIT_REALTIME or 0 */
	uint32_t owner;		/* Windows thread id of the waiting thread */
	uint32_t alert;		/* optional extra "alert" object fd, 0 = none */
	uint32_t pad;		/* must be 0 */
};

/* Windows allows at most 64 objects in one WaitForMultipleObjects call. */
#define NTSYNC_MAX_WAIT_COUNT	64

/* ioctls on the DEVICE fd (/dev/ntsync). */
#define NTSYNC_IOC_CREATE_SEM		_IOW ('N', 0x80, struct ntsync_sem_args)
#define NTSYNC_IOC_WAIT_ANY		_IOWR('N', 0x82, struct ntsync_wait_args)
#define NTSYNC_IOC_WAIT_ALL		_IOWR('N', 0x83, struct ntsync_wait_args)
#define NTSYNC_IOC_CREATE_MUTEX		_IOW ('N', 0x84, struct ntsync_mutex_args)
#define NTSYNC_IOC_CREATE_EVENT		_IOW ('N', 0x87, struct ntsync_event_args)

/* ioctls on an OBJECT fd (returned by one of the CREATE_* calls). */
#define NTSYNC_IOC_SEM_RELEASE		_IOWR('N', 0x81, uint32_t)
#define NTSYNC_IOC_MUTEX_UNLOCK		_IOWR('N', 0x85, struct ntsync_mutex_args)
#define NTSYNC_IOC_MUTEX_KILL		_IOW ('N', 0x86, uint32_t)
#define NTSYNC_IOC_EVENT_SET		_IOR ('N', 0x88, uint32_t)
#define NTSYNC_IOC_EVENT_RESET		_IOR ('N', 0x89, uint32_t)
#define NTSYNC_IOC_EVENT_PULSE		_IOR ('N', 0x8a, uint32_t)
#define NTSYNC_IOC_SEM_READ		_IOR ('N', 0x8b, struct ntsync_sem_args)
#define NTSYNC_IOC_MUTEX_READ		_IOR ('N', 0x8c, struct ntsync_mutex_args)
#define NTSYNC_IOC_EVENT_READ		_IOR ('N', 0x8d, struct ntsync_event_args)

#endif /* _NTSYNC_H_ */
