/*-
 * procvm_linux: process_vm_readv/process_vm_writev in the Linuxulator
 * (Hearth PLAN 82).
 *
 * The Linuxulator (linux64.ko) answers Linux syscalls 310
 * (process_vm_readv) and 311 (process_vm_writev) with a stub that logs
 * "not implemented" and returns ENOSYS (sys/compat/linux/linux_dummy.c).
 * Linux programs that use them (Wine on Linux, debuggers, and the helper
 * program Easy Anti-Cheat's module execs under the Linuxulator) fail.
 *
 * This module points those two entries of the Linuxulator's syscall table
 * (linux_sysent[], exported by linux64.ko) at real implementations built
 * on procvm_rw() from procvm.ko (same checks as /proc/<pid>/mem), and puts
 * the stubs back when it is unloaded.  The Linuxulator converts FreeBSD
 * errno values to Linux ones for every syscall it runs, so EFAULT, ESRCH,
 * EPERM, EINVAL reach the Linux program as Linux numbers.  Linux and
 * FreeBSD amd64 share the iovec layout (pointer, size_t) and pid numbers.
 */

#include <sys/param.h>		/* basic types */
#include <sys/systm.h>		/* printf() */
#include <sys/kernel.h>		/* SYSINIT machinery used by module macros */
#include <sys/module.h>		/* DECLARE_MODULE, MODULE_DEPEND */
#include <sys/sysent.h>		/* struct sysent, sy_call_t */
#include <sys/proc.h>		/* struct thread, td_retval */
#include <sys/uio.h>		/* struct iovec, UIO_READ/UIO_WRITE */

#include "procvm.h"		/* procvm_rw() from procvm.ko */

#define LINUX_SYS_process_vm_readv	310	/* amd64 Linux syscall numbers */
#define LINUX_SYS_process_vm_writev	311	/* (sys/amd64/linux/syscalls.master) */

extern struct sysent linux_sysent[];	/* linux64.ko's syscall table */

/* Linux passes the six arguments in registers; one register_t each. */
struct linux_procvm_args {
	register_t pid;		/* target pid (same numbers as FreeBSD) */
	register_t lvec;	/* const struct iovec *local_iov */
	register_t liovcnt;	/* local iovec count */
	register_t rvec;	/* const struct iovec *remote_iov */
	register_t riovcnt;	/* remote iovec count */
	register_t flags;	/* must be 0 */
};

/* The stubs we replace, kept to put them back on unload. */
static sy_call_t *old_readv;
static sy_call_t *old_writev;

/* Linux process_vm_readv(2). */
static int
linux_procvm_readv(struct thread *td, struct linux_procvm_args *uap)
{
	ssize_t done;		/* bytes copied */
	int error;

	error = procvm_rw(td, (pid_t)uap->pid, (const struct iovec *)uap->lvec,
	    uap->liovcnt, (const struct iovec *)uap->rvec, uap->riovcnt,
	    uap->flags, UIO_READ, &done);
	if (error == 0)
		td->td_retval[0] = done;	/* return value for the Linux program */
	return (error);			/* the Linuxulator maps it to a Linux errno */
}

/* Linux process_vm_writev(2). */
static int
linux_procvm_writev(struct thread *td, struct linux_procvm_args *uap)
{
	ssize_t done;
	int error;

	error = procvm_rw(td, (pid_t)uap->pid, (const struct iovec *)uap->lvec,
	    uap->liovcnt, (const struct iovec *)uap->rvec, uap->riovcnt,
	    uap->flags, UIO_WRITE, &done);
	if (error == 0)
		td->td_retval[0] = done;
	return (error);
}

/* Patch the table on load, restore it on unload. */
static int
procvm_linux_modevent(module_t mod, int what, void *arg)
{
	switch (what) {
	case MOD_LOAD:
		/* remember the "not implemented" stubs ... */
		old_readv = linux_sysent[LINUX_SYS_process_vm_readv].sy_call;
		old_writev = linux_sysent[LINUX_SYS_process_vm_writev].sy_call;
		/* ... and install ours; sy_narg (6) is already right in the table */
		linux_sysent[LINUX_SYS_process_vm_readv].sy_call = (sy_call_t *)linux_procvm_readv;
		linux_sysent[LINUX_SYS_process_vm_writev].sy_call = (sy_call_t *)linux_procvm_writev;
		printf("procvm_linux: Linux process_vm_readv/writev (310/311) enabled\n");
		return (0);
	case MOD_UNLOAD:
		/* put the original stubs back before our code goes away */
		linux_sysent[LINUX_SYS_process_vm_readv].sy_call = old_readv;
		linux_sysent[LINUX_SYS_process_vm_writev].sy_call = old_writev;
		return (0);
	default:
		return (EOPNOTSUPP);	/* MOD_SHUTDOWN etc.: nothing to do */
	}
}

static moduledata_t procvm_linux_mod = { "procvm_linux", procvm_linux_modevent, NULL };
/* After the Linuxulator itself is set up (SI_SUB_EXEC), order: last. */
DECLARE_MODULE(procvm_linux, procvm_linux_mod, SI_SUB_EXEC, SI_ORDER_ANY);
MODULE_VERSION(procvm_linux, 1);
MODULE_DEPEND(procvm_linux, linux64, 1, 1, 1);	/* needs linux_sysent */
MODULE_DEPEND(procvm_linux, procvm, 1, 1, 1);	/* needs procvm_rw() */
