/*-
 * procvm: process_vm_readv/process_vm_writev for FreeBSD (Hearth PLAN 82).
 *
 * The problem: Wine's wineserver reads and writes the memory of other Wine
 * processes for NtReadVirtualMemory/NtWriteVirtualMemory.  On Linux it uses
 * process_vm_readv/writev(2): one syscall, the target keeps running.
 * FreeBSD has no such syscall.  Our port so far opened /proc/<pid>/mem (or
 * linprocfs' copy) for every single access and used pread/pwrite on it:
 * correct (the target keeps running), but a path lookup, an open and a
 * close per access.  Older Wine fell back to ptrace, which stops the whole
 * target process (that froze Farlight 84).
 *
 * What this module adds: two syscalls with exactly Linux's arguments,
 *
 *   ssize_t procvm_readv(pid_t pid, const struct iovec *local_iov,
 *       u_long liovcnt, const struct iovec *remote_iov, u_long riovcnt,
 *       u_long flags);
 *   ssize_t procvm_writev(...same...);
 *
 * registered with dynamic syscall numbers (SYSCALL_MODULE).  User space
 * finds a number with modfind("sys/procvm_readv") + modstat(): the module
 * data holds the number (see tests/procvm_test.c and the wineserver patch).
 *
 * How it works: the same kernel path as procfs' "mem" file
 * (sys/fs/procfs/procfs_mem.c): proc_rwmem() on a held process, with
 * PRVM_CHECK_DEBUG (the caller must be allowed to debug the target: same
 * uid and no setuid, or root; p_candebug(), exactly as for ptrace and
 * /proc/<pid>/mem) and PRVM_BLOCK_EXEC (the target cannot exec while we
 * copy).  So it allows nothing that /proc/<pid>/mem does not already allow.
 *
 * Linux semantics kept: the data of the remote iovecs is copied in order
 * to/from the local iovecs in order; the result is the number of bytes
 * copied; a transfer stops at the first remote range that cannot be
 * accessed (partial count returned, or the error if nothing was copied);
 * flags must be 0; at most UIO_MAXIOV (1024) iovecs per side.
 *
 * procvm_linux.ko (procvm_linux.c) uses procvm_rw() below for the
 * Linuxulator's process_vm_readv/writev (Linux syscalls 310/311).
 */

#include <sys/param.h>		/* basic types, MIN() */
#include <sys/systm.h>		/* copyin(), printf() */
#include <sys/kernel.h>		/* SYSINIT machinery used by module macros */
#include <sys/module.h>		/* DECLARE_MODULE, MODULE_VERSION */
#include <sys/sysent.h>		/* struct sysent, SYSCALL_MODULE */
#include <sys/sysproto.h>	/* struct thread argument conventions */
#include <sys/lock.h>		/* lock types used by the process mutex */
#include <sys/mutex.h>		/* mtx_lock/unlock: PRELE() takes the process lock */
#include <sys/proc.h>		/* struct proc, pget(), PRELE(), proc_rwmem() */
#include <sys/ptrace.h>		/* proc_rwmem() prototype */
#include <sys/uio.h>		/* struct iovec, struct uio, UIO_MAXIOV */
#include <sys/malloc.h>		/* malloc(), free(), M_TEMP */

#include "procvm.h"		/* procvm_rw() shared with procvm_linux.ko */

/*
 * Copy between the calling process and process `pid`.
 *   td      the calling thread (its address space holds the local iovecs)
 *   ulocal  user pointer to the caller's local iovec array
 *   uremote user pointer to the remote iovec array (addresses in `pid`)
 *   rw      UIO_READ: remote -> local (readv); UIO_WRITE: local -> remote
 *   done    set to the number of bytes copied
 * Returns 0 (with *done possibly short) or an errno when nothing was copied.
 */
int
procvm_rw(struct thread *td, pid_t pid, const struct iovec *ulocal,
    u_long liovcnt, const struct iovec *uremote, u_long riovcnt,
    u_long flags, enum uio_rw rw, ssize_t *done)
{
	struct iovec *local = NULL;	/* kernel copy of the local iovec array */
	struct iovec *remote = NULL;	/* kernel copy of the remote iovec array */
	struct proc *p;			/* the target process, held while we copy */
	u_long li = 0, ri;		/* current local / remote iovec index */
	size_t loff = 0;		/* bytes already used of local[li] */
	ssize_t total = 0;		/* bytes copied so far */
	int error = 0;			/* first error seen */

	*done = 0;						/* nothing copied yet */
	if (flags != 0)						/* Linux: flags must be 0 */
		return (EINVAL);
	if (liovcnt > UIO_MAXIOV || riovcnt > UIO_MAXIOV)	/* Linux: IOV_MAX limit */
		return (EINVAL);
	if (liovcnt == 0 || riovcnt == 0)			/* nothing to copy: 0 bytes */
		return (0);

	/* Bring both iovec arrays into the kernel (they live in user memory). */
	local = malloc(liovcnt * sizeof(*local), M_TEMP, M_WAITOK);	/* may sleep, never NULL */
	remote = malloc(riovcnt * sizeof(*remote), M_TEMP, M_WAITOK);
	error = copyin(ulocal, local, liovcnt * sizeof(*local));	/* EFAULT on a bad pointer */
	if (error == 0)
		error = copyin(uremote, remote, riovcnt * sizeof(*remote));
	if (error != 0)
		goto out;

	/*
	 * Find the target and hold it (it cannot be freed while held).
	 * PGET_NOTWEXIT: not a process that is exiting.  The permission
	 * check (p_candebug) is done by proc_rwmem() via PRVM_CHECK_DEBUG,
	 * the same as for /proc/<pid>/mem.  pget() returns it unlocked.
	 */
	error = pget(pid, PGET_HOLD | PGET_NOTWEXIT, &p);
	if (error != 0)
		goto out;

	/* Walk the remote ranges in order, feeding them from/to the local ones. */
	for (ri = 0; ri < riovcnt && error == 0; ri++) {
		size_t roff = 0;			/* bytes done of remote[ri] */

		while (roff < remote[ri].iov_len) {
			struct iovec chunk;		/* one piece of local buffer */
			struct uio uio;			/* describes one proc_rwmem() copy */
			size_t n;			/* size of this piece */

			while (li < liovcnt && loff == local[li].iov_len) {	/* skip used-up local iovecs */
				li++;
				loff = 0;
			}
			if (li == liovcnt)		/* local buffers full: stop (Linux does the same) */
				goto copied;
			n = MIN(remote[ri].iov_len - roff, local[li].iov_len - loff);	/* largest piece both sides allow */

			chunk.iov_base = (char *)local[li].iov_base + loff;	/* where in the caller's memory */
			chunk.iov_len = n;
			uio.uio_iov = &chunk;		/* one local piece ... */
			uio.uio_iovcnt = 1;
			uio.uio_offset = (off_t)(uintptr_t)remote[ri].iov_base + roff;	/* ... at this target address */
			uio.uio_resid = n;		/* bytes to move */
			uio.uio_segflg = UIO_USERSPACE;	/* chunk is in the caller's user space */
			uio.uio_rw = rw;		/* direction, seen from the target's memory */
			uio.uio_td = td;		/* the caller (owner of the user buffer) */

			/* The same call and flags as procfs_mem.c: debug check, block exec. */
			error = proc_rwmem(p, &uio, PRVM_CHECK_DEBUG | PRVM_BLOCK_EXEC);
			total += n - uio.uio_resid;	/* count what really moved, even on error */
			if (error != 0 || uio.uio_resid != 0) {	/* target range not (fully) accessible */
				if (error == 0)
					error = EFAULT;	/* short copy without an error code: unmapped */
				break;			/* Linux: stop at the first bad remote range */
			}
			roff += n;			/* advance in the remote range ... */
			loff += n;			/* ... and in the local buffer */
		}
	}
copied:
	PRELE(p);					/* drop our hold on the target */
	if (total > 0)					/* Linux: a partial copy returns its count */
		error = 0;
out:
	free(local, M_TEMP);				/* free(NULL) is fine */
	free(remote, M_TEMP);
	*done = total;
	return (error);
}

/*
 * The native syscalls.  Arguments arrive one per register (register_t);
 * this struct matches that layout for the six Linux-style arguments.
 */
struct procvm_args {
	register_t pid;		/* target process id */
	register_t lvec;	/* const struct iovec *local_iov */
	register_t liovcnt;	/* number of local iovecs */
	register_t rvec;	/* const struct iovec *remote_iov */
	register_t riovcnt;	/* number of remote iovecs */
	register_t flags;	/* must be 0 */
};

/* procvm_readv(2): copy from `pid` into our buffers; returns bytes copied. */
static int
sys_procvm_readv(struct thread *td, struct procvm_args *uap)
{
	ssize_t done;		/* bytes copied */
	int error;

	error = procvm_rw(td, (pid_t)uap->pid, (const struct iovec *)uap->lvec,
	    uap->liovcnt, (const struct iovec *)uap->rvec, uap->riovcnt,
	    uap->flags, UIO_READ, &done);
	if (error == 0)
		td->td_retval[0] = done;	/* syscall return value in %rax */
	return (error);			/* errno for the caller (or 0) */
}

/* procvm_writev(2): copy from our buffers into `pid`; returns bytes copied. */
static int
sys_procvm_writev(struct thread *td, struct procvm_args *uap)
{
	ssize_t done;		/* bytes copied */
	int error;

	error = procvm_rw(td, (pid_t)uap->pid, (const struct iovec *)uap->lvec,
	    uap->liovcnt, (const struct iovec *)uap->rvec, uap->riovcnt,
	    uap->flags, UIO_WRITE, &done);
	if (error == 0)
		td->td_retval[0] = done;
	return (error);
}

/* sysent entries: 6 arguments each, handler, no audit event, MP-safe. */
static struct sysent procvm_readv_sysent = {
	.sy_narg = 6,				/* six register arguments */
	.sy_call = (sy_call_t *)sys_procvm_readv,
	.sy_auevent = AUE_NULL,			/* no audit record */
	.sy_flags = 0,
	.sy_thrcnt = SY_THR_STATIC,		/* lives as long as the module */
};
static struct sysent procvm_writev_sysent = {
	.sy_narg = 6,
	.sy_call = (sy_call_t *)sys_procvm_writev,
	.sy_auevent = AUE_NULL,
	.sy_flags = 0,
	.sy_thrcnt = SY_THR_STATIC,
};

/* NO_SYSCALL: let the kernel pick free syscall numbers at load time. */
static int procvm_readv_nr = NO_SYSCALL;
static int procvm_writev_nr = NO_SYSCALL;

/* Load/unload messages; the module data (modstat) carries the number. */
static int
procvm_readv_load(struct module *m, int what, void *arg)
{
	if (what == MOD_LOAD)
		printf("procvm: procvm_readv is syscall %d\n", procvm_readv_nr);
	return (0);
}
static int
procvm_writev_load(struct module *m, int what, void *arg)
{
	if (what == MOD_LOAD)
		printf("procvm: procvm_writev is syscall %d\n", procvm_writev_nr);
	return (0);
}

/*
 * Register both syscalls.  Each SYSCALL_MODULE creates a module named
 * "sys/<name>" whose modstat data.intval is the syscall number.
 */
SYSCALL_MODULE(procvm_readv, &procvm_readv_nr, &procvm_readv_sysent,
    procvm_readv_load, NULL);
SYSCALL_MODULE(procvm_writev, &procvm_writev_nr, &procvm_writev_sysent,
    procvm_writev_load, NULL);

/* The module itself (procvm_linux.ko depends on this name and version). */
static moduledata_t procvm_mod = { "procvm", NULL, NULL };
DECLARE_MODULE(procvm, procvm_mod, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(procvm, 1);
