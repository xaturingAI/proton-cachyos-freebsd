/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * ntsync.c - Windows NT synchronization primitives for Wine, as a FreeBSD
 *            kernel module.  Provides /dev/ntsync with the same ioctl
 *            interface as the Linux ntsync driver.
 *
 * ===========================================================================
 * READ THIS FIRST: HOW THE WHOLE THING FITS TOGETHER
 * ===========================================================================
 *
 * Windows programs synchronize threads with three kinds of kernel objects:
 *
 *   semaphore - a counter.  "Signaled" while count > 0.  A successful wait
 *               takes one unit (count--).  ReleaseSemaphore adds to it.
 *   mutex     - a lock with an owner (a thread id) and a recursion count.
 *               "Signaled" for a thread if nobody owns it OR that thread
 *               already owns it.  A successful wait makes the thread the
 *               owner (count++).  If the owner dies without unlocking, the
 *               mutex is "abandoned": the next waiter gets it but is told so.
 *   event     - a flag.  "Signaled" when set.  An auto-reset event is cleared
 *               again by the one waiter it wakes; a manual-reset event stays
 *               set and wakes everyone until someone resets it.
 *
 * and they wait on them with WaitForSingleObject / WaitForMultipleObjects,
 * either for ANY one object or for ALL objects at the same time.
 *
 * Without this module, Wine asks its wineserver process to do every wait,
 * which costs a round trip over a unix socket each time.  With it, the game
 * thread calls ioctl() on /dev/ntsync and the kernel does the wait directly.
 *
 * Main data structures (all defined below):
 *
 *   struct ntsync_device  - one per open() of /dev/ntsync.  In practice that
 *                           means one per wineserver, i.e. one per Wine
 *                           prefix.  Holds the ONE lock that protects every
 *                           object and every waiter belonging to it.
 *
 *   struct ntsync_obj     - one semaphore, mutex or event.  Each object is a
 *                           file descriptor of its own (like an eventfd), so
 *                           it can be passed between processes and is freed
 *                           automatically when the last fd is closed.
 *
 *   struct ntsync_q       - one sleeping thread's wait request ("q" for
 *                           queue entry).  Lives only during one WAIT ioctl.
 *
 *   struct ntsync_q_entry - links one ntsync_q into one object's waiter list.
 *                           A wait on 5 objects has 5 entries (+1 for the
 *                           optional alert object).
 *
 * Call flow:
 *
 *   userland open("/dev/ntsync")      -> ntsync_open()       (device created)
 *   ioctl(devfd, CREATE_SEM/...)      -> ntsync_dev_ioctl()  -> ntsync_create_obj()
 *   ioctl(devfd, WAIT_ANY/WAIT_ALL)   -> ntsync_dev_ioctl()  -> ntsync_wait()
 *   ioctl(objfd, SEM_RELEASE/...)     -> ntsync_obj_ioctl()  -> ntsync_*_ioctl helpers
 *                                          -> ntsync_wake_waiters()  (wake sleepers)
 *   close(objfd) (last reference)     -> ntsync_obj_close()  (object freed)
 *   close(devfd) (last reference)     -> ntsync_dev_dtor()   (device released)
 *
 * Locking rule (simple on purpose): every field of every object and every
 * wait queue of a device is protected by that device's `lock` mutex.  This
 * is coarser than Linux (which has a lock per object plus a device-wide
 * lock for wait-all), but it is easy to reason about and still far cheaper
 * than a wineserver round trip.  A finer-grained design can come later.
 *
 * Wake-up rule ("hand-off"): when an object becomes signaled, the thread
 * that signaled it ALSO performs the acquisition on behalf of the sleeping
 * waiter (takes the semaphore unit, sets the mutex owner, clears the
 * auto-reset event) and records which object it got in q->signaled.  The
 * sleeper then wakes and just reads the result.  This is required for
 * EVENT_PULSE (set, wake, reset in one step): if waiters re-checked the
 * state themselves after waking, the event would already be reset again.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/capsicum.h>
#include <sys/condvar.h>
#include <sys/conf.h>
#include <sys/fcntl.h>
#include <sys/file.h>
#include <sys/filedesc.h>
#include <sys/filio.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/queue.h>
#include <sys/refcount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysent.h>
#include <sys/time.h>
#include <sys/user.h>

#include "ntsync.h"

/* All our allocations are tagged "ntsync"; see `vmstat -m | grep ntsync`. */
static MALLOC_DEFINE(M_NTSYNC, "ntsync", "NT synchronization objects");

/*
 * Number of live devices + objects.  Used only by the module unload handler
 * (ntsync_modevent): we must refuse to unload while any object fd still
 * exists, because that fd points at code (ntsync_obj_fileops) inside this
 * module.
 */
static volatile u_int ntsync_live_count;

/* ======================================================================== */
/* Data structures                                                          */
/* ======================================================================== */

/* One open instance of /dev/ntsync.  Created by ntsync_open(). */
struct ntsync_device {
	struct mtx	lock;		/* protects ALL objects/waiters below */
	u_int		refcount;	/* 1 for the open device file + 1 per object */
};

enum ntsync_type {
	NTSYNC_TYPE_SEM,
	NTSYNC_TYPE_MUTEX,
	NTSYNC_TYPE_EVENT,
};

struct ntsync_q;

/*
 * Links one waiting thread (struct ntsync_q) into one object's waiter list.
 * Stored inside the ntsync_q itself, one per object being waited on.
 */
struct ntsync_q_entry {
	TAILQ_ENTRY(ntsync_q_entry) link;	/* position in obj->*_waiters */
	struct ntsync_q		*q;		/* the waiting thread */
	struct ntsync_obj	*obj;		/* the object waited on */
	uint32_t		 index;		/* position in the wait list;
						   == q->count for the alert */
};
TAILQ_HEAD(ntsync_waiter_list, ntsync_q_entry);

/*
 * One semaphore, mutex or event.  Pointed to by file->f_data of its object
 * fd.  Created by ntsync_create_obj(), freed by ntsync_obj_close().
 */
struct ntsync_obj {
	struct ntsync_device	*dev;	/* owning device (holds a ref on it) */
	enum ntsync_type	 type;
	union {
		struct {
			uint32_t count;
			uint32_t max;
		} sem;
		struct {
			uint32_t count;		/* recursion count */
			uint32_t owner;		/* thread id, 0 = unowned */
			bool	 ownerdead;	/* abandoned by a dead owner */
		} mutex;
		struct {
			bool manual;		/* manual-reset? */
			bool signaled;
		} event;
	} u;
	/* Threads in WAIT_ANY (and alert entries of WAIT_ALL) on this object. */
	struct ntsync_waiter_list any_waiters;
	/* Threads in WAIT_ALL that include this object. */
	struct ntsync_waiter_list all_waiters;
};

/*
 * One thread's wait request.  Allocated by ntsync_wait() for the duration
 * of one WAIT_ANY / WAIT_ALL ioctl and freed before it returns.
 */
struct ntsync_q {
	struct cv	cv;		/* the thread sleeps on this */
	uint32_t	owner;		/* waiter's Windows thread id */
	bool		all;		/* WAIT_ALL (true) or WAIT_ANY (false) */
	bool		ownerdead;	/* OUT: we got an abandoned mutex */
	int		signaled;	/* OUT: -1 = still waiting, else index */
	uint32_t	count;		/* number of real objects (no alert) */
	struct ntsync_obj *alert;	/* optional alert object, or NULL */
	/* Up to 64 objects + 1 alert; only the first (count + alert?1:0) used. */
	struct ntsync_q_entry entries[NTSYNC_MAX_WAIT_COUNT + 1];
	struct file	*files[NTSYNC_MAX_WAIT_COUNT + 1];
};

/* ======================================================================== */
/* Device reference counting                                                */
/* ======================================================================== */

/*
 * Drop one reference on a device and free it when the last one goes.
 * Called by: ntsync_dev_dtor() (device fd closed) and ntsync_obj_close()
 * (an object of this device was closed).
 */
static void
ntsync_dev_release(struct ntsync_device *dev)
{
	if (refcount_release(&dev->refcount)) {
		mtx_destroy(&dev->lock);
		free(dev, M_NTSYNC);
		atomic_subtract_int(&ntsync_live_count, 1);
	}
}

/* ======================================================================== */
/* Object state helpers (all require dev->lock to be held)                  */
/* ======================================================================== */

/*
 * Is `obj` currently available to thread `owner`?  Pure check, no change.
 * Called by: the wake-up code and the fast path of ntsync_wait().
 */
static bool
ntsync_is_signaled(struct ntsync_obj *obj, uint32_t owner)
{
	mtx_assert(&obj->dev->lock, MA_OWNED);

	switch (obj->type) {
	case NTSYNC_TYPE_SEM:
		return (obj->u.sem.count != 0);
	case NTSYNC_TYPE_MUTEX:
		/* Owned by someone else: not available to us. */
		if (obj->u.mutex.owner != 0 && obj->u.mutex.owner != owner)
			return (false);
		/* Recursion count would overflow: treat as not available. */
		return (obj->u.mutex.count < UINT32_MAX);
	case NTSYNC_TYPE_EVENT:
		return (obj->u.event.signaled);
	}
	return (false);
}

/*
 * Consume `obj` on behalf of wait request `q`: this is what "the wait
 * succeeded" means for each object type.  Caller has already checked
 * ntsync_is_signaled().
 * Called by: ntsync_try_wake_any(), ntsync_try_wake_all(), ntsync_wait().
 */
static void
ntsync_acquire(struct ntsync_obj *obj, struct ntsync_q *q)
{
	mtx_assert(&obj->dev->lock, MA_OWNED);

	switch (obj->type) {
	case NTSYNC_TYPE_SEM:
		obj->u.sem.count--;
		break;
	case NTSYNC_TYPE_MUTEX:
		if (obj->u.mutex.ownerdead) {
			/* Report the abandonment once, to this waiter. */
			q->ownerdead = true;
			obj->u.mutex.ownerdead = false;
		}
		obj->u.mutex.count++;
		obj->u.mutex.owner = q->owner;
		break;
	case NTSYNC_TYPE_EVENT:
		if (!obj->u.event.manual)
			obj->u.event.signaled = false;
		break;
	}
}

/* ======================================================================== */
/* Waking sleeping threads                                                  */
/* ======================================================================== */

/*
 * For a WAIT_ALL request: if EVERY object in it is signaled right now,
 * acquire all of them atomically (we hold the device lock, so nothing can
 * change in between) and wake the thread.
 * Called by: ntsync_wake_waiters() and the fast path of ntsync_wait().
 */
static void
ntsync_try_wake_all(struct ntsync_q *q)
{
	uint32_t i;

	if (q->signaled != -1)
		return;		/* already satisfied by someone else */

	for (i = 0; i < q->count; i++) {
		if (!ntsync_is_signaled(q->entries[i].obj, q->owner))
			return;
	}
	for (i = 0; i < q->count; i++)
		ntsync_acquire(q->entries[i].obj, q);

	q->signaled = 0;	/* WAIT_ALL success always reports index 0 */
	cv_signal(&q->cv);
}

/*
 * Hand `obj` to as many WAIT_ANY sleepers as its state allows (one for an
 * auto-reset event or a mutex, several for a semaphore with count > 1, all
 * of them for a manual-reset event).  Waiters are served in FIFO order.
 * Called by: ntsync_wake_waiters().
 */
static void
ntsync_try_wake_any(struct ntsync_obj *obj)
{
	struct ntsync_q_entry *entry;
	struct ntsync_q *q;

	TAILQ_FOREACH(entry, &obj->any_waiters, link) {
		q = entry->q;
		if (q->signaled != -1)
			continue;	/* this thread already got something */
		if (!ntsync_is_signaled(obj, q->owner))
			continue;	/* e.g. mutex owned by another thread */
		ntsync_acquire(obj, q);
		q->signaled = entry->index;
		cv_signal(&q->cv);
	}
}

/*
 * The state of `obj` just changed in a way that may satisfy waiters.
 * WAIT_ALL waiters are tried first (same order as Linux), then WAIT_ANY.
 * Called by: every ioctl that can make an object signaled
 * (SEM_RELEASE, MUTEX_UNLOCK, MUTEX_KILL, EVENT_SET, EVENT_PULSE).
 */
static void
ntsync_wake_waiters(struct ntsync_obj *obj)
{
	struct ntsync_q_entry *entry;

	mtx_assert(&obj->dev->lock, MA_OWNED);

	TAILQ_FOREACH(entry, &obj->all_waiters, link)
		ntsync_try_wake_all(entry->q);
	ntsync_try_wake_any(obj);
}

/* ======================================================================== */
/* Object file descriptors                                                  */
/* ======================================================================== */

static fo_ioctl_t	ntsync_obj_ioctl;
static fo_stat_t	ntsync_obj_stat;
static fo_close_t	ntsync_obj_close;
static fo_fill_kinfo_t	ntsync_obj_fill_kinfo;

/*
 * The "methods" of an object fd.  The kernel calls these when userland
 * does ioctl()/fstat()/close() on the fd.  read/write/poll/etc. are not
 * supported (the invfo_* helpers just return an error), exactly like Linux.
 * DFLAG_PASSABLE lets wineserver send these fds to game processes.
 */
static const struct fileops ntsync_obj_fileops = {
	.fo_read = invfo_rdwr,
	.fo_write = invfo_rdwr,
	.fo_truncate = invfo_truncate,
	.fo_ioctl = ntsync_obj_ioctl,
	.fo_poll = invfo_poll,
	.fo_kqfilter = invfo_kqfilter,
	.fo_stat = ntsync_obj_stat,
	.fo_close = ntsync_obj_close,
	.fo_chmod = invfo_chmod,
	.fo_chown = invfo_chown,
	.fo_sendfile = invfo_sendfile,
	.fo_fill_kinfo = ntsync_obj_fill_kinfo,
	.fo_flags = DFLAG_PASSABLE,
};

/*
 * Turn a file descriptor number from userland into our object, taking a
 * reference on the file so it cannot be closed under us.  The caller must
 * fdrop(*fpp) when done.  Fails with EINVAL if the fd is not an ntsync
 * object of the same device (Linux behaves the same way).
 * Called by: ntsync_wait() for every fd in the wait list and the alert fd.
 */
static int
ntsync_get_obj(struct thread *td, struct ntsync_device *dev, int fd,
    struct file **fpp, struct ntsync_obj **objp)
{
	struct ntsync_obj *obj;
	struct file *fp;
	int error;

	error = fget(td, fd, &cap_no_rights, &fp);
	if (error != 0)
		return (error);
	obj = fp->f_data;
	if (fp->f_ops != &ntsync_obj_fileops || obj == NULL || obj->dev != dev) {
		fdrop(fp, td);
		return (EINVAL);
	}
	*fpp = fp;
	*objp = obj;
	return (0);
}

/*
 * Create a new object, wrap it in a new file descriptor and return the fd
 * number to userland as the ioctl's return value (Wine does
 * `fd = ioctl(dev, NTSYNC_IOC_CREATE_EVENT, &args)`).  FreeBSD's syscall
 * layer returns td->td_retval[0] to userland, so we store the fd there.
 * The fd is created close-on-exec, like on Linux.
 * Called by: ntsync_dev_ioctl() for the three CREATE_* commands, after it
 * has validated the arguments and filled in `init` (type + initial state).
 */
static int
ntsync_create_obj(struct thread *td, struct ntsync_device *dev,
    const struct ntsync_obj *init)
{
	struct ntsync_obj *obj;
	struct file *fp;
	int error, fd;

	obj = malloc(sizeof(*obj), M_NTSYNC, M_WAITOK | M_ZERO);
	obj->type = init->type;
	obj->u = init->u;
	TAILQ_INIT(&obj->any_waiters);
	TAILQ_INIT(&obj->all_waiters);

	/* Allocate a file that is not yet visible in the fd table... */
	error = falloc_noinstall(td, &fp);
	if (error != 0) {
		free(obj, M_NTSYNC);
		return (error);
	}

	/* ...the object keeps its device alive... */
	refcount_acquire(&dev->refcount);
	obj->dev = dev;
	atomic_add_int(&ntsync_live_count, 1);

	/* ...attach the object and our methods to the file... */
	finit(fp, FREAD | FWRITE, DTYPE_NONE, obj, &ntsync_obj_fileops);

	/* ...and only now publish it as a file descriptor. */
	error = finstall(td, fp, &fd, O_CLOEXEC, NULL);
	/* Drop falloc's reference; on failure this calls ntsync_obj_close(). */
	fdrop(fp, td);
	if (error == 0)
		td->td_retval[0] = fd;
	return (error);
}

/*
 * Last reference to an object fd went away: free the object.  No thread can
 * be waiting on it, because every waiter holds a file reference (taken in
 * ntsync_get_obj()) for as long as it is queued.
 * Called by: the kernel (fdrop) via ntsync_obj_fileops.fo_close.
 */
static int
ntsync_obj_close(struct file *fp, struct thread *td)
{
	struct ntsync_obj *obj = fp->f_data;

	if (obj == NULL)
		return (0);
	KASSERT(TAILQ_EMPTY(&obj->any_waiters) && TAILQ_EMPTY(&obj->all_waiters),
	    ("ntsync: object freed with waiters"));
	fp->f_data = NULL;
	ntsync_dev_release(obj->dev);
	free(obj, M_NTSYNC);
	atomic_subtract_int(&ntsync_live_count, 1);
	return (0);
}

/*
 * fstat() on an object fd.  Nothing in Wine needs real data here; we
 * report an owner-only regular-ish file so tools do not choke.
 * Called by: the kernel via ntsync_obj_fileops.fo_stat.
 */
static int
ntsync_obj_stat(struct file *fp, struct stat *sb, struct ucred *active_cred)
{
	bzero(sb, sizeof(*sb));
	sb->st_mode = S_IFREG | S_IRUSR | S_IWUSR;
	sb->st_uid = fp->f_cred->cr_uid;
	sb->st_gid = fp->f_cred->cr_gid;
	sb->st_ino = (ino_t)(uintptr_t)fp->f_data;	/* unique per object */
	return (0);
}

/*
 * procstat/fstat description of an object fd ("unknown" type).
 * Called by: the kernel via ntsync_obj_fileops.fo_fill_kinfo.
 */
static int
ntsync_obj_fill_kinfo(struct file *fp, struct kinfo_file *kif,
    struct filedesc *fdp)
{
	kif->kf_type = KF_TYPE_UNKNOWN;
	return (0);
}

/* ======================================================================== */
/* Per-object ioctls                                                        */
/* ======================================================================== */

/*
 * ReleaseSemaphore: add *data to the count, return the previous count in
 * *data.  EOVERFLOW if that would exceed max (Wine maps this to
 * STATUS_SEMAPHORE_LIMIT_EXCEEDED).
 */
static int
ntsync_sem_release(struct ntsync_obj *obj, uint32_t *data)
{
	uint32_t add = *data, prev;

	if (obj->type != NTSYNC_TYPE_SEM)
		return (EINVAL);
	prev = obj->u.sem.count;
	if (add > obj->u.sem.max - prev)	/* overflow-safe "prev+add > max" */
		return (EOVERFLOW);
	obj->u.sem.count = prev + add;
	ntsync_wake_waiters(obj);
	*data = prev;
	return (0);
}

/*
 * ReleaseMutex: args->owner must be the current owner (else EPERM, which
 * Wine maps to STATUS_MUTANT_NOT_OWNED).  Decrement the recursion count,
 * free the mutex when it reaches 0, return the previous count.
 */
static int
ntsync_mutex_unlock(struct ntsync_obj *obj, struct ntsync_mutex_args *args)
{
	uint32_t prev;

	if (obj->type != NTSYNC_TYPE_MUTEX || args->owner == 0)
		return (EINVAL);
	if (obj->u.mutex.owner != args->owner)
		return (EPERM);
	prev = obj->u.mutex.count;
	if (--obj->u.mutex.count == 0)
		obj->u.mutex.owner = 0;
	ntsync_wake_waiters(obj);
	args->count = prev;
	return (0);
}

/*
 * A thread died while owning this mutex (wineserver calls this from its
 * thread cleanup).  Release it completely and mark it abandoned, so the
 * next thread to get it receives EOWNERDEAD / STATUS_ABANDONED.
 */
static int
ntsync_mutex_kill(struct ntsync_obj *obj, uint32_t owner)
{
	if (obj->type != NTSYNC_TYPE_MUTEX || owner == 0)
		return (EINVAL);
	if (obj->u.mutex.owner != owner)
		return (EPERM);
	obj->u.mutex.ownerdead = true;
	obj->u.mutex.owner = 0;
	obj->u.mutex.count = 0;
	ntsync_wake_waiters(obj);
	return (0);
}

/*
 * SetEvent / ResetEvent / PulseEvent.  All three return the previous
 * "signaled" state in *prev.  Pulse = set, wake whoever can be woken, then
 * reset - possible only because of the hand-off wake rule (see top).
 */
static int
ntsync_event_change(struct ntsync_obj *obj, u_long cmd, uint32_t *prev)
{
	if (obj->type != NTSYNC_TYPE_EVENT)
		return (EINVAL);
	*prev = obj->u.event.signaled;
	switch (cmd) {
	case NTSYNC_IOC_EVENT_SET:
		obj->u.event.signaled = true;
		ntsync_wake_waiters(obj);
		break;
	case NTSYNC_IOC_EVENT_RESET:
		obj->u.event.signaled = false;
		break;
	case NTSYNC_IOC_EVENT_PULSE:
		obj->u.event.signaled = true;
		ntsync_wake_waiters(obj);
		obj->u.event.signaled = false;
		break;
	}
	return (0);
}

/*
 * Entry point for ioctl() on an OBJECT fd.  FreeBSD's ioctl layer has
 * already copied the argument struct into kernel memory (`data`) and will
 * copy it back to userland if we return 0.  We take the device lock once
 * here and dispatch to the helpers above.
 * Called by: the kernel via ntsync_obj_fileops.fo_ioctl.
 */
static int
ntsync_obj_ioctl(struct file *fp, u_long cmd, void *data,
    struct ucred *active_cred, struct thread *td)
{
	struct ntsync_obj *obj = fp->f_data;
	struct ntsync_device *dev = obj->dev;
	int error = 0;

	/* fcntl(O_NONBLOCK / O_ASYNC) end up here; they mean nothing for us. */
	if (cmd == FIONBIO || cmd == FIOASYNC)
		return (0);

	mtx_lock(&dev->lock);
	switch (cmd) {
	case NTSYNC_IOC_SEM_RELEASE:
		error = ntsync_sem_release(obj, data);
		break;
	case NTSYNC_IOC_MUTEX_UNLOCK:
		error = ntsync_mutex_unlock(obj, data);
		break;
	case NTSYNC_IOC_MUTEX_KILL:
		error = ntsync_mutex_kill(obj, *(uint32_t *)data);
		break;
	case NTSYNC_IOC_EVENT_SET:
	case NTSYNC_IOC_EVENT_RESET:
	case NTSYNC_IOC_EVENT_PULSE:
		error = ntsync_event_change(obj, cmd, data);
		break;
	case NTSYNC_IOC_SEM_READ: {
		struct ntsync_sem_args *args = data;

		if (obj->type != NTSYNC_TYPE_SEM) {
			error = EINVAL;
			break;
		}
		args->count = obj->u.sem.count;
		args->max = obj->u.sem.max;
		break;
	}
	case NTSYNC_IOC_MUTEX_READ: {
		struct ntsync_mutex_args *args = data;

		if (obj->type != NTSYNC_TYPE_MUTEX) {
			error = EINVAL;
			break;
		}
		args->owner = obj->u.mutex.owner;
		args->count = obj->u.mutex.count;
		/* Wine only looks at errno here, not at args. */
		if (obj->u.mutex.ownerdead)
			error = EOWNERDEAD;
		break;
	}
	case NTSYNC_IOC_EVENT_READ: {
		struct ntsync_event_args *args = data;

		if (obj->type != NTSYNC_TYPE_EVENT) {
			error = EINVAL;
			break;
		}
		args->manual = obj->u.event.manual;
		args->signaled = obj->u.event.signaled;
		break;
	}
	default:
		error = ENOTTY;
		break;
	}
	mtx_unlock(&dev->lock);
	return (error);
}

/* ======================================================================== */
/* Waiting                                                                  */
/* ======================================================================== */

/*
 * Convert the absolute timeout from userland into an absolute "sbintime"
 * on the kernel's uptime clock, which is what cv_timedwait_sig_sbt() with
 * C_ABSOLUTE expects.  Returns false for "wait forever".
 *
 *  - Without NTSYNC_WAIT_REALTIME the timeout is CLOCK_MONOTONIC, which on
 *    FreeBSD is the same clock as the kernel's uptime: convert units only.
 *  - With NTSYNC_WAIT_REALTIME it is wall-clock time: we convert it once,
 *    using the current difference between wall clock and uptime.  (If the
 *    wall clock is changed during the wait we do not notice; Linux does.
 *    Wine uses realtime only for rare absolute-date timeouts.)
 *
 * Called by: ntsync_wait().
 */
static bool
ntsync_deadline(const struct ntsync_wait_args *args, sbintime_t *deadline)
{
	struct timespec now_real, now_up;
	uint64_t ns = args->timeout, now_up_ns, now_real_ns;

	if (ns == UINT64_MAX)
		return (false);

	if (args->flags & NTSYNC_WAIT_REALTIME) {
		nanotime(&now_real);
		nanouptime(&now_up);
		now_real_ns = (uint64_t)now_real.tv_sec * 1000000000 + now_real.tv_nsec;
		now_up_ns = (uint64_t)now_up.tv_sec * 1000000000 + now_up.tv_nsec;
		/* remaining = timeout - now; already in the past -> "now". */
		ns = now_up_ns + (ns > now_real_ns ? ns - now_real_ns : 0);
	}
	/* sbintime_t holds about 68 years; anything later is "forever". */
	if (ns >= (uint64_t)INT32_MAX * 1000000000)
		return (false);
	*deadline = nstosbt(ns);
	return (true);
}

/*
 * Linux's WAIT ioctl stores the index of the abandoned mutex in args->index
 * AND fails with EOWNERDEAD.  FreeBSD's ioctl layer only copies the
 * argument struct back to userland when the ioctl returns 0, so the index
 * would be lost.  Wine needs it (it returns STATUS_ABANDONED_WAIT_0 + index).
 * We therefore write that one field back ourselves, using the user pointer
 * that was passed to the ioctl(2) system call (3rd syscall argument).  This
 * is only done for a native 64-bit ioctl(2) call, which is what Wine's
 * unix-side code always is.
 * Called by: ntsync_wait() when it is about to return EOWNERDEAD.
 */
static void
ntsync_copyout_index_on_error(struct thread *td, uint32_t index)
{
	char *uargs;

	if (td->td_sa.code != SYS_ioctl || SV_CURPROC_FLAG(SV_ILP32))
		return;
	uargs = (char *)(uintptr_t)td->td_sa.args[2];
	(void)copyout(&index, uargs + offsetof(struct ntsync_wait_args, index),
	    sizeof(index));
}

/*
 * WAIT_ANY / WAIT_ALL (WaitForMultipleObjects).  Steps:
 *
 *   1. validate the arguments and copy in the fd array;
 *   2. turn every fd into an object (holding a file ref on each);
 *   3. under the device lock, try to satisfy the wait immediately
 *      ("fast path" - the common case for uncontended locks);
 *   4. otherwise queue ourselves on every object and sleep until a waker
 *      hands us an object (q->signaled != -1), the timeout passes or a
 *      signal arrives;
 *   5. unqueue, drop the file refs and report the result.
 *
 * Result for userland: 0 + args->index on success (index == count means
 * "the alert object fired"); ETIMEDOUT; EINTR/ERESTART on a signal (Wine
 * retries with the same absolute timeout); EOWNERDEAD + index when an
 * abandoned mutex was acquired.
 *
 * Called by: ntsync_dev_ioctl().
 */
static int
ntsync_wait(struct thread *td, struct ntsync_device *dev,
    struct ntsync_wait_args *args, bool all)
{
	uint32_t fds[NTSYNC_MAX_WAIT_COUNT];
	struct ntsync_q *q;
	struct ntsync_obj *obj;
	sbintime_t deadline = 0;
	bool has_deadline;
	uint32_t i, j, nfiles = 0, total;
	int error;

	/* --- 1. validate ------------------------------------------------- */
	if ((args->flags & ~NTSYNC_WAIT_REALTIME) != 0 || args->pad != 0)
		return (EINVAL);
	if (args->count > NTSYNC_MAX_WAIT_COUNT)
		return (EINVAL);
	if (args->count != 0) {
		error = copyin((void *)(uintptr_t)args->objs, fds,
		    args->count * sizeof(fds[0]));
		if (error != 0)
			return (error);
	}
	has_deadline = ntsync_deadline(args, &deadline);

	q = malloc(sizeof(*q), M_NTSYNC, M_WAITOK | M_ZERO);
	cv_init(&q->cv, "ntsync");
	q->owner = args->owner;
	q->all = all;
	q->signaled = -1;
	q->count = args->count;

	/* --- 2. look up every object (and the optional alert) ------------- */
	for (i = 0; i < args->count; i++) {
		error = ntsync_get_obj(td, dev, fds[i], &q->files[i], &obj);
		if (error != 0)
			goto out_files;
		nfiles++;
		q->entries[i].q = q;
		q->entries[i].obj = obj;
		q->entries[i].index = i;
	}
	if (args->alert != 0) {
		error = ntsync_get_obj(td, dev, args->alert, &q->files[i], &obj);
		if (error != 0)
			goto out_files;
		nfiles++;
		q->alert = obj;
		q->entries[i].q = q;
		q->entries[i].obj = obj;
		q->entries[i].index = args->count;	/* "alert" index */
	}
	total = nfiles;

	/* WAIT_ALL on the same object twice is invalid (as on Windows/Linux). */
	if (all) {
		for (i = 0; i < q->count; i++)
			for (j = i + 1; j < q->count; j++)
				if (q->entries[i].obj == q->entries[j].obj) {
					error = EINVAL;
					goto out_files;
				}
	}

	mtx_lock(&dev->lock);

	/* --- 3. fast path: can we succeed right now? ---------------------- */
	if (all) {
		ntsync_try_wake_all(q);
	} else {
		for (i = 0; i < q->count; i++) {
			obj = q->entries[i].obj;
			if (ntsync_is_signaled(obj, q->owner)) {
				ntsync_acquire(obj, q);
				q->signaled = i;
				break;
			}
		}
	}
	if (q->signaled == -1 && q->alert != NULL &&
	    ntsync_is_signaled(q->alert, q->owner)) {
		ntsync_acquire(q->alert, q);
		q->signaled = q->count;
	}

	/* --- 4. slow path: queue and sleep -------------------------------- */
	error = 0;
	/*
	 * Deadline already passed (e.g. WaitForSingleObject(h, 0), a "poll"
	 * games do constantly): report the timeout right away instead of
	 * queueing and arming a timer only to be woken by it immediately.
	 */
	if (q->signaled == -1 && has_deadline && deadline <= sbinuptime())
		error = EWOULDBLOCK;	/* becomes ETIMEDOUT in step 5 */
	else if (q->signaled == -1) {
		for (i = 0; i < total; i++) {
			struct ntsync_q_entry *e = &q->entries[i];

			/* The alert always behaves as a WAIT_ANY member. */
			if (all && e->index != q->count)
				TAILQ_INSERT_TAIL(&e->obj->all_waiters, e, link);
			else
				TAILQ_INSERT_TAIL(&e->obj->any_waiters, e, link);
		}

		while (q->signaled == -1 && error == 0) {
			if (has_deadline)
				error = cv_timedwait_sig_sbt(&q->cv, &dev->lock,
				    deadline, 0, C_ABSOLUTE);
			else
				error = cv_wait_sig(&q->cv, &dev->lock);
		}

		for (i = 0; i < total; i++) {
			struct ntsync_q_entry *e = &q->entries[i];

			if (all && e->index != q->count)
				TAILQ_REMOVE(&e->obj->all_waiters, e, link);
			else
				TAILQ_REMOVE(&e->obj->any_waiters, e, link);
		}
	}
	mtx_unlock(&dev->lock);

	/* --- 5. report ------------------------------------------------------ */
	if (q->signaled != -1) {
		/* Success wins even if a timeout/signal raced with it. */
		args->index = q->signaled;
		if (q->ownerdead) {
			ntsync_copyout_index_on_error(td, args->index);
			error = EOWNERDEAD;
		} else {
			error = 0;
		}
	} else if (error == EWOULDBLOCK) {
		error = ETIMEDOUT;
	}
	/* else: EINTR or ERESTART from the signal, passed through. */

out_files:
	for (i = 0; i < nfiles; i++)
		fdrop(q->files[i], td);
	cv_destroy(&q->cv);
	free(q, M_NTSYNC);
	return (error);
}

/* ======================================================================== */
/* The /dev/ntsync character device                                         */
/* ======================================================================== */

static d_open_t		ntsync_open;
static d_ioctl_t	ntsync_dev_ioctl;

static struct cdevsw ntsync_cdevsw = {
	.d_version = D_VERSION,
	.d_open = ntsync_open,
	.d_ioctl = ntsync_dev_ioctl,
	.d_name = "ntsync",
};

static struct cdev *ntsync_cdev;	/* the /dev/ntsync node */

/*
 * The device file opened by ntsync_open() was closed for the last time
 * (by every process it was passed to).  Objects may still exist and keep
 * the device alive through their own references.
 * Called by: devfs, registered in ntsync_open() via devfs_set_cdevpriv().
 */
static void
ntsync_dev_dtor(void *data)
{
	ntsync_dev_release(data);
}

/*
 * open("/dev/ntsync"): create a fresh, independent ntsync_device and attach
 * it to this open file ("cdevpriv"), so later ioctls on the same fd - even
 * from other processes it was passed to - find it again.
 * Called by: devfs when userland opens /dev/ntsync.
 */
static int
ntsync_open(struct cdev *cdev, int oflags, int devtype, struct thread *td)
{
	struct ntsync_device *dev;
	int error;

	dev = malloc(sizeof(*dev), M_NTSYNC, M_WAITOK | M_ZERO);
	mtx_init(&dev->lock, "ntsync device", NULL, MTX_DEF);
	refcount_init(&dev->refcount, 1);
	atomic_add_int(&ntsync_live_count, 1);

	error = devfs_set_cdevpriv(dev, ntsync_dev_dtor);
	if (error != 0)
		ntsync_dev_release(dev);
	return (error);
}

/*
 * ioctl() on the DEVICE fd: create objects and wait.  For CREATE_* we
 * check the arguments the same way Linux does, then let
 * ntsync_create_obj() make the fd.
 * Called by: devfs when userland calls ioctl() on a /dev/ntsync fd.
 */
static int
ntsync_dev_ioctl(struct cdev *cdev, u_long cmd, caddr_t data, int fflag,
    struct thread *td)
{
	struct ntsync_device *dev;
	struct ntsync_obj init;
	int error;

	error = devfs_get_cdevpriv((void **)&dev);
	if (error != 0)
		return (error);

	bzero(&init, sizeof(init));
	switch (cmd) {
	case NTSYNC_IOC_CREATE_SEM: {
		struct ntsync_sem_args *args = (void *)data;

		if (args->count > args->max)
			return (EINVAL);
		init.type = NTSYNC_TYPE_SEM;
		init.u.sem.count = args->count;
		init.u.sem.max = args->max;
		return (ntsync_create_obj(td, dev, &init));
	}
	case NTSYNC_IOC_CREATE_MUTEX: {
		struct ntsync_mutex_args *args = (void *)data;

		/* Owned <=> count > 0.  Anything else is inconsistent. */
		if ((args->owner == 0) != (args->count == 0))
			return (EINVAL);
		init.type = NTSYNC_TYPE_MUTEX;
		init.u.mutex.owner = args->owner;
		init.u.mutex.count = args->count;
		return (ntsync_create_obj(td, dev, &init));
	}
	case NTSYNC_IOC_CREATE_EVENT: {
		struct ntsync_event_args *args = (void *)data;

		init.type = NTSYNC_TYPE_EVENT;
		init.u.event.manual = args->manual != 0;
		init.u.event.signaled = args->signaled != 0;
		return (ntsync_create_obj(td, dev, &init));
	}
	case NTSYNC_IOC_WAIT_ANY:
		return (ntsync_wait(td, dev, (void *)data, false));
	case NTSYNC_IOC_WAIT_ALL:
		return (ntsync_wait(td, dev, (void *)data, true));
	default:
		return (ENOTTY);
	}
}

/* ======================================================================== */
/* Module load / unload                                                     */
/* ======================================================================== */

/*
 * Create the /dev/ntsync node (root:wheel, mode 0666).
 * Called by: ntsync_modevent() on load, and again on a refused unload.
 */
static int
ntsync_make_node(void)
{
	struct make_dev_args mda;

	make_dev_args_init(&mda);
	mda.mda_devsw = &ntsync_cdevsw;
	mda.mda_uid = UID_ROOT;
	mda.mda_gid = GID_WHEEL;
	mda.mda_mode = 0666;
	return (make_dev_s(&mda, &ntsync_cdev, "ntsync"));
}

/*
 * Called by the kernel on `kldload ntsync` / `kldunload ntsync`.
 * Load: create /dev/ntsync, readable and writable by everyone (0666) so
 * that games running as a normal user can use it - it only gives access to
 * objects created through your own open file, nothing system-wide.
 * Unload: refused (EBUSY) while any device or object is still in use.
 */
static int
ntsync_modevent(module_t mod, int type, void *arg)
{
	switch (type) {
	case MOD_LOAD:
		return (ntsync_make_node());
	case MOD_UNLOAD:
		if (atomic_load_int(&ntsync_live_count) != 0)
			return (EBUSY);
		destroy_dev(ntsync_cdev);
		/*
		 * Someone may have opened /dev/ntsync between the check above
		 * and destroy_dev() (which waits for running calls to finish).
		 * If so, stay loaded and put the node back, so the module is
		 * not left loaded but unreachable.
		 */
		if (atomic_load_int(&ntsync_live_count) != 0) {
			(void)ntsync_make_node();
			return (EBUSY);
		}
		return (0);
	default:
		return (EOPNOTSUPP);
	}
}

DEV_MODULE(ntsync, ntsync_modevent, NULL);
MODULE_VERSION(ntsync, 1);
