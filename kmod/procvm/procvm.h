/*-
 * procvm.h: the copy routine procvm.ko exports for procvm_linux.ko.
 * See procvm.c for what it does and which checks it makes.
 */
#ifndef PROCVM_H
#define PROCVM_H

#include <sys/types.h>		/* pid_t, ssize_t, u_long */
#include <sys/uio.h>		/* struct iovec, enum uio_rw */

struct thread;			/* the calling kernel thread */

/*
 * Copy between the caller and process `pid` like Linux's
 * process_vm_readv (rw = UIO_READ) / process_vm_writev (rw = UIO_WRITE).
 * ulocal/uremote are user pointers to iovec arrays.  Returns 0 with the
 * byte count in *done (possibly short), or an errno if nothing was copied.
 */
int procvm_rw(struct thread *td, pid_t pid, const struct iovec *ulocal,
    u_long liovcnt, const struct iovec *uremote, u_long riovcnt,
    u_long flags, enum uio_rw rw, ssize_t *done);

#endif /* PROCVM_H */
