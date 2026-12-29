/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * winesud.c - "Wine Syscall User Dispatch" for FreeBSD: lets Wine catch
 *             raw `syscall` instructions executed by Windows code, the way
 *             Linux's prctl(PR_SET_SYSCALL_USER_DISPATCH) does.
 *
 * ===========================================================================
 * READ THIS FIRST: HOW THE WHOLE THING FITS TOGETHER
 * ===========================================================================
 *
 * The problem (see winesud.h for the long version): anti-cheat code inside a
 * Windows game executes `syscall` with a WINDOWS syscall number in %eax.
 * FreeBSD reads that number as a FREEBSD syscall number and either kills
 * the game with SIGSYS or runs an unrelated FreeBSD syscall.
 *
 * How FreeBSD runs a syscall (sys/amd64/amd64/trap.c, kern/subr_syscall.c):
 *
 *   user `syscall` -> amd64_syscall() -> syscallenter():
 *       error = p->p_sysent->sv_fetch_syscall_args(td);   <-- our hook
 *       error = sa->callp->sy_call(td, sa->args);         <-- runs the call
 *       p->p_sysent->sv_set_syscall_retval(td, error);    <-- sets %rax
 *
 * `p_sysent` is a per-process pointer to a `struct sysentvec`: the table
 * that describes the process ABI (syscall table, signal delivery, ...).
 * Every FreeBSD amd64 program points at the same static one.
 *
 * What this module does:
 *
 *   1. When a Wine thread calls ioctl(WINESUD_IOC_ON) on /dev/winesud, the
 *      module makes a COPY of the process's sysentvec ("clone"), with two
 *      functions replaced:
 *        sv_fetch_syscall_args -> winesud_fetch_syscall_args()
 *        sv_onexec_old         -> winesud_onexec_old()
 *      and points the process's p_sysent at the clone.  Everything else in
 *      the copy is identical, so the process behaves exactly as before.
 *      One clone per original sysentvec is shared by all such processes.
 *
 *   2. It stores the thread's settings (selector address, allowed ranges)
 *      in the thread's OSD ("object specific data": a per-thread slot the
 *      kernel offers to modules).  Threads that never called the ioctl
 *      have nothing there and are never touched.
 *
 *   3. On each syscall of that process, winesud_fetch_syscall_args() looks
 *      at the thread's settings.  If the syscall must be blocked, it does
 *      not fetch arguments; it points the syscall at winesud_blocked(),
 *      which queues SIGSYS and returns EJUSTRETURN.  EJUSTRETURN tells
 *      the kernel "do not touch the registers", so %rax still holds the
 *      Windows syscall number and %rip points just after `syscall` when
 *      Wine's SIGSYS handler runs.  Otherwise the normal function runs.
 *
 *   4. exec() of a new program calls winesud_onexec_old(), which drops the
 *      thread's settings; the new program gets the normal sysentvec back
 *      from the ELF loader.  A thread exiting frees its settings through
 *      the OSD destructor, winesud_thread_free().
 *
 *   5. fork() calls winesud_fork() (a process_fork event handler), which
 *      gives the child's thread a copy of the forking thread's settings,
 *      so raw syscalls in a forked child are blocked too (PLAN.md 45).
 *
 * Call flow summary:
 *
 *   ioctl(fd, WINESUD_IOC_ON)  -> winesud_ioctl() -> winesud_on()
 *   ioctl(fd, WINESUD_IOC_OFF) -> winesud_ioctl() -> osd_thread_del()
 *   every syscall of a process using a clone
 *                              -> winesud_fetch_syscall_args()
 *                                   -> winesud_must_block()
 *                                   -> winesud_divert() -> winesud_blocked()
 *   exec()                     -> winesud_onexec_old()
 *   fork()                     -> winesud_fork() (child gets a copy)
 *   thread exit / OFF / unload -> winesud_thread_free()
 *   kldload / kldunload        -> winesud_modevent()
 *
 * Locking:
 *   winesud_lock (sx) protects the clone table, the `winesud_unloading`
 *   flag and switching a process to a clone.  The per-thread settings need
 *   no lock: only the thread itself writes them (in its own ioctl) or reads
 *   them (in its own syscalls); the destructor runs when no one else can
 *   see them any more.
 */

#include <sys/param.h>		/* basic kernel types and macros */
#include <sys/systm.h>		/* printf, memset, fubyte */
#include <sys/conf.h>		/* cdevsw, make_dev_s, destroy_dev */
#include <sys/eventhandler.h>	/* process_fork event */
#include <sys/kernel.h>		/* SYSINIT-level module plumbing */
#include <sys/lock.h>		/* needed before mutex.h / sx.h */
#include <sys/malloc.h>		/* malloc, free, MALLOC_DEFINE */
#include <sys/module.h>		/* DEV_MODULE, MODULE_VERSION */
#include <sys/mutex.h>		/* PROC_LOCK is a mutex */
#include <sys/osd.h>		/* per-thread module data (OSD) */
#include <sys/proc.h>		/* struct proc, struct thread, allproc */
#include <sys/signalvar.h>	/* ksiginfo_t, trapsignal */
#include <sys/sx.h>		/* sx lock */
#include <sys/sysent.h>		/* struct sysentvec, struct sysent */

#include <bsm/audit_kevents.h>	/* AUE_NULL: "no audit event" */

#include <vm/vm.h>		/* needed before vm_map.h */
#include <vm/pmap.h>		/* needed before vm_map.h */
#include <vm/vm_map.h>		/* struct vmspace: vm_shp_base */

#include <machine/frame.h>	/* struct trapframe: saved user registers */

#include "winesud.h"		/* the ioctl interface shared with Wine */

/* Memory type for our allocations; shows up in `vmstat -m` as "winesud". */
static MALLOC_DEFINE(M_WINESUD, "winesud", "Wine syscall user dispatch");

/*
 * Length of the x86-64 `syscall` instruction (0f 05).  The saved %rip
 * points just AFTER the instruction; subtracting this gives its address,
 * which is what we report in si_addr (Linux does the same).
 */
#define	SYSCALL_INSN_LEN	2

/*
 * How many different original sysentvecs we may clone.  On amd64 there are
 * two FreeBSD 64-bit ones (4-level and 5-level page tables); 4 leaves room.
 */
#define	WINESUD_MAX_SV		4

/*
 * One clone of a process ABI description.  `sv` MUST be usable as a plain
 * struct sysentvec (the kernel only ever sees &clone->sv); `orig` lets us
 * call the original functions.  Found from p_sysent with __containerof().
 */
struct winesud_sv {
	struct sysentvec	 sv;	/* the copy the kernel uses */
	struct sysentvec	*orig;	/* what it was copied from */
};

/*
 * One thread's settings, stored in that thread's OSD slot.  Same meaning
 * as the fields of struct winesud_args (see winesud.h).
 */
struct winesud_thread {
	uint64_t		selector;	/* user address of selector byte, 0 = none */
	uint32_t		nranges;	/* used entries in ranges[] */
	struct winesud_range	ranges[WINESUD_MAX_RANGES]; /* always allowed */
};

static struct sx winesud_lock;			/* see "Locking" above */
static struct winesud_sv *winesud_svs[WINESUD_MAX_SV]; /* clone table */
static bool winesud_unloading;			/* set while unload checks */
static u_int winesud_osd_slot;			/* our per-thread OSD slot */
static struct cdev *winesud_cdev;		/* the /dev/winesud node */
static eventhandler_tag winesud_fork_tag;	/* our process_fork hook */

/* ======================================================================== */
/* The blocked-syscall path                                                 */
/* ======================================================================== */

/*
 * Runs INSTEAD of the syscall the thread asked for, when that syscall was
 * blocked.  Queues SIGSYS for the thread and returns EJUSTRETURN so that
 * no register is changed.
 * Called by: syscallenter(), through winesud_blocked_sysent.sy_call, after
 * winesud_divert() pointed td_sa.callp at it.
 */
static int
winesud_blocked(struct thread *td, void *uap __unused)
{
	ksiginfo_t ksi;		/* the signal information we send */
	struct trapframe *tf = td->td_frame;	/* the user registers */

	/*
	 * Make the trap frame hold what the user registers really are, the
	 * way Linux reports them to a SIGSYS handler.  FreeBSD's fast
	 * `syscall` entry (fast_syscall_common in amd64/exception.S) is
	 * built for FreeBSD syscalls only: it stores the user's %r10 (the
	 * 4th argument) in the tf_rcx slot and never writes tf_r10 or
	 * tf_r11, so those two slots hold stale values from an earlier trap.
	 * sendsig() copies the frame into the handler's ucontext as it is,
	 * so without this Wine would read a garbage %r10, which is the
	 * 1st argument of an NT syscall and the 4th of a Linux one.
	 * (Seen in Marvel Rivals: NtProtectVirtualMemory got process handle
	 * 0x1426d8cec instead of -1.)
	 */
	tf->tf_r10 = tf->tf_rcx;	/* real user %r10, parked in tf_rcx */
	tf->tf_rcx = tf->tf_rip;	/* `syscall` put the return rip in %rcx */
	tf->tf_r11 = tf->tf_rflags;	/* ...and the user rflags in %r11 */
	/*
	 * Return to user mode through the full-iret path, which restores
	 * every register from the frame.  sendsig() sets this too; doing it
	 * here as well keeps the frame consistent even if no handler runs.
	 */
	set_pcb_flags(td->td_pcb, PCB_FULL_IRET);

	ksiginfo_init_trap(&ksi);		/* zero it; mark as a trap */
	ksi.ksi_signo = SIGSYS;			/* "bad system call" */
	ksi.ksi_code = WINESUD_SI_CODE;		/* "blocked by winesud" */
	/* Address of the `syscall` instruction itself. */
	ksi.ksi_addr = (void *)(td->td_frame->tf_rip - SYSCALL_INSN_LEN);
	/* The number that was in %eax (the Windows syscall number). */
	ksi.ksi_trapno = (int)td->td_sa.original_code;
	/*
	 * trapsignal() delivers the signal to THIS thread when it returns to
	 * user mode.  Like a CPU fault, it cannot be ignored: if the program
	 * has SIGSYS blocked or ignored, it is killed (same as Linux).
	 */
	trapsignal(td, &ksi);
	return (EJUSTRETURN);	/* leave %rax, %rdx and flags untouched */
}

/*
 * The fake syscall-table entry used for blocked syscalls.  No arguments,
 * allowed in capability mode (so a sandboxed thread still gets SIGSYS and
 * not ECAPMODE), and "static" so syscallenter() does not try to count
 * users of it the way it does for syscalls loaded by modules.
 */
static struct sysent winesud_blocked_sysent = {
	.sy_call = winesud_blocked,	/* what runs */
	.sy_narg = 0,			/* takes no arguments */
	.sy_flags = SYF_CAPENABLED,	/* allowed in capsicum mode */
	.sy_auevent = AUE_NULL,		/* nothing to audit */
	.sy_thrcnt = SY_THR_STATIC,	/* not module-registered */
};

/*
 * Prepare td_sa (the "current syscall" record) so that syscallenter()
 * calls winesud_blocked() instead of a real syscall.
 * Called by: winesud_fetch_syscall_args() when winesud_must_block() said so.
 */
static int
winesud_divert(struct thread *td)
{
	struct syscall_args *sa = &td->td_sa;	/* this thread's record */

	/* Keep the Windows number for winesud_blocked() (and debuggers). */
	sa->original_code = (int)td->td_frame->tf_rax;
	/*
	 * Report a code that is NOT a valid FreeBSD syscall number, so that
	 * audit, ktrace and DTrace never mistake the Windows number for a
	 * FreeBSD syscall (e.g. 0x0f would be logged as "chmod").
	 */
	sa->code = td->td_proc->p_sysent->sv_size;
	sa->callp = &winesud_blocked_sysent;	/* what syscallenter runs */
	memset(sa->args, 0, sizeof(sa->args));	/* no arguments */
	td->td_retval[0] = 0;			/* not used (EJUSTRETURN) */
	td->td_retval[1] = 0;			/* not used (EJUSTRETURN) */
	return (0);				/* "arguments fetched fine" */
}

/*
 * Decide whether this syscall of this thread must be blocked.
 * Rules, in order (see winesud.h):
 *   1. the instruction is in one of the thread's allowed ranges -> run it
 *   2. the instruction is in the shared page (signal-return trampoline,
 *      vdso), which the C library's signal code must always use -> run it
 *   3. the selector byte says ALLOW -> run it
 *   4. otherwise -> block it
 * Called by: winesud_fetch_syscall_args(), on every syscall of a thread
 * that has settings.
 */
static bool
winesud_must_block(struct thread *td, const struct winesud_thread *wt)
{
	struct proc *p = td->td_proc;		/* the thread's process */
	uint64_t rip = td->td_frame->tf_rip;	/* where the syscall came from */
	uint64_t shp;				/* start of the shared page */
	uint32_t i;				/* loop counter */
	int sel;				/* selector byte value */

	/* Rule 1.  `rip - start < len` is a one-compare range test. */
	for (i = 0; i < wt->nranges; i++) {
		if (rip - wt->ranges[i].start < wt->ranges[i].len)
			return (false);
	}

	/* Rule 2.  The shared page holds the code that calls sigreturn(). */
	shp = p->p_vmspace->vm_shp_base;
	if (shp != 0 && rip - shp < p->p_sysent->sv_shared_page_len)
		return (false);

	/* Rule 3.  Read one byte from user memory (may fault: returns -1). */
	if (wt->selector != 0) {
		sel = fubyte((const void *)(uintptr_t)wt->selector);
		if (sel == WINESUD_SELECTOR_ALLOW)
			return (false);
		/* BLOCK, any other value, or unreadable: block (fail safe). */
	}

	return (true);	/* Rule 4. */
}

/*
 * Our replacement for the process's sv_fetch_syscall_args.  Runs at the
 * start of EVERY syscall of a process that uses a clone, from every thread.
 * Threads without settings (the usual case for non-Wine threads) go
 * straight to the original function; the cost is one OSD lookup.
 * Called by: syscallenter() via p->p_sysent->sv_fetch_syscall_args.
 */
static int
winesud_fetch_syscall_args(struct thread *td)
{
	struct winesud_sv *wsv;		/* the clone this process uses */
	struct winesud_thread *wt;	/* this thread's settings, or NULL */

	/* p_sysent points at clone->sv; get the whole clone back. */
	wsv = __containerof(td->td_proc->p_sysent, struct winesud_sv, sv);
	/*
	 * The unlocked OSD read is safe: only this thread changes its own
	 * slot (in its own ioctl), and it is busy making this syscall.
	 */
	wt = osd_thread_get_unlocked(td, winesud_osd_slot);
	if (__predict_true(wt == NULL) || !winesud_must_block(td, wt))
		return (wsv->orig->sv_fetch_syscall_args(td)); /* normal path */
	return (winesud_divert(td));	/* blocked: SIGSYS instead */
}

/*
 * Our replacement for sv_onexec_old, which exec() calls on the OLD image
 * just before replacing the address space.  The selector address and the
 * ranges mean nothing in the new program, so drop them.  The ELF loader
 * then installs the new program's normal sysentvec.
 * Called by: exec_new_vmspace() in kern_exec.c.
 */
static void
winesud_onexec_old(struct thread *td)
{
	struct winesud_sv *wsv;		/* the clone this process uses */

	wsv = __containerof(td->td_proc->p_sysent, struct winesud_sv, sv);
	osd_thread_del(td, winesud_osd_slot);	/* frees settings, if any */
	if (wsv->orig->sv_onexec_old != NULL)	/* then the original work */
		wsv->orig->sv_onexec_old(td);
}

/* ======================================================================== */
/* Clones and per-thread settings                                           */
/* ======================================================================== */

/*
 * Is `sv` one of our clones?
 * Called by: winesud_get_clone(), winesud_modevent() (unload check).
 * Caller holds winesud_lock (shared or exclusive).
 */
static bool
winesud_is_clone(const struct sysentvec *sv)
{
	int i;	/* loop counter */

	for (i = 0; i < WINESUD_MAX_SV; i++) {
		if (winesud_svs[i] != NULL && &winesud_svs[i]->sv == sv)
			return (true);
	}
	return (false);
}

/*
 * Return the clone to use for a process whose p_sysent is `cur`: `cur`
 * itself if it already is a clone, an existing clone of `cur`, or a new
 * one.  Returns NULL if the table is full (should never happen).
 * Called by: winesud_on().  Caller holds winesud_lock exclusively.
 */
static struct winesud_sv *
winesud_get_clone(struct sysentvec *cur)
{
	struct winesud_sv *wsv;	/* candidate / new clone */
	int i, freeslot = -1;	/* loop counter, first empty table slot */

	for (i = 0; i < WINESUD_MAX_SV; i++) {
		wsv = winesud_svs[i];
		if (wsv == NULL) {
			if (freeslot < 0)
				freeslot = i;	/* remember for later */
			continue;
		}
		if (&wsv->sv == cur || wsv->orig == cur)
			return (wsv);		/* already have one */
	}
	if (freeslot < 0)
		return (NULL);			/* table full */

	wsv = malloc(sizeof(*wsv), M_WINESUD, M_WAITOK | M_ZERO);
	wsv->sv = *cur;		/* copy every field of the original */
	wsv->orig = cur;	/* remember the original */
	/* The only two differences from the original: */
	wsv->sv.sv_fetch_syscall_args = winesud_fetch_syscall_args;
	wsv->sv.sv_onexec_old = winesud_onexec_old;
	winesud_svs[freeslot] = wsv;	/* publish it */
	return (wsv);
}

/*
 * OSD destructor: frees one thread's settings.
 * Called by the OSD code on: thread exit (osd_thread_exit), WINESUD_IOC_OFF
 * and exec (osd_thread_del), and module unload (osd_thread_deregister).
 */
static void
winesud_thread_free(void *value)
{
	free(value, M_WINESUD);
}

/*
 * Handle WINESUD_IOC_ON: check the arguments, switch the process to a
 * clone if needed, and store the calling thread's settings.
 * Called by: winesud_ioctl().
 */
static int
winesud_on(struct thread *td, const struct winesud_args *a)
{
	struct proc *p = td->td_proc;	/* calling process */
	struct sysentvec *cur;		/* its current ABI description */
	struct winesud_sv *wsv;		/* the clone it will use */
	struct winesud_thread *wt;	/* the thread's settings */
	void **rsv;			/* pre-allocated OSD storage */
	uint32_t i;			/* loop counter */
	int error;			/* return value */

	/* --- Check the arguments. --- */
	if (a->flags != 0 || a->nranges > WINESUD_MAX_RANGES)
		return (EINVAL);
	for (i = 0; i < a->nranges; i++) {
		/* A range may not wrap around the end of the address space. */
		if (a->ranges[i].start + a->ranges[i].len < a->ranges[i].start)
			return (EINVAL);
	}

	/*
	 * --- Only for native FreeBSD 64-bit programs. ---
	 * The register layout our hook relies on (%rax = number, %rip after
	 * the instruction) is the one cpu_fetch_syscall_args() uses; Linux
	 * binaries (Linuxulator) and 32-bit programs use other functions.
	 */
	cur = p->p_sysent;
	if ((cur->sv_flags & SV_ABI_MASK) != SV_ABI_FREEBSD ||
	    (cur->sv_flags & SV_LP64) == 0)
		return (EOPNOTSUPP);

	/* --- Switch the process to a clone. --- */
	sx_xlock(&winesud_lock);
	if (winesud_unloading) {		/* kldunload in progress */
		sx_xunlock(&winesud_lock);
		return (EBUSY);
	}
	if (!winesud_is_clone(cur) &&
	    cur->sv_fetch_syscall_args != cpu_fetch_syscall_args) {
		sx_xunlock(&winesud_lock);	/* some other, unknown ABI */
		return (EOPNOTSUPP);
	}
	wsv = winesud_get_clone(cur);
	if (wsv == NULL) {
		sx_xunlock(&winesud_lock);
		return (ENOMEM);
	}
	PROC_LOCK(p);
	/*
	 * Other threads may be in the middle of syscalls; that is fine, the
	 * clone has the same functions and tables as the original except
	 * for the fetch hook, which behaves normally for threads without
	 * settings.
	 */
	p->p_sysent = &wsv->sv;
	PROC_UNLOCK(p);
	sx_xunlock(&winesud_lock);

	/* --- Store the thread's settings. --- */
	wt = osd_thread_get_unlocked(td, winesud_osd_slot);
	if (wt == NULL) {
		/* First ON for this thread: allocate and attach settings. */
		wt = malloc(sizeof(*wt), M_WINESUD, M_WAITOK | M_ZERO);
		rsv = osd_reserve(winesud_osd_slot);	/* cannot fail */
		error = osd_thread_set_reserved(td, winesud_osd_slot, rsv, wt);
		if (error != 0) {
			free(wt, M_WINESUD);
			return (error);
		}
	}
	/*
	 * Fill in (or update) the settings.  No lock: only this thread reads
	 * them, and it is busy in this ioctl.
	 */
	wt->selector = a->selector;
	wt->nranges = a->nranges;
	memcpy(wt->ranges, a->ranges, sizeof(wt->ranges));
	return (0);
}

/*
 * process_fork event: give the child's thread a copy of the settings of
 * the thread that called fork().  The child's only thread IS a copy of
 * that thread: same code, same memory, same selector byte (at the same
 * address), same allowed ranges.  Without this, a forked child's raw
 * syscalls reach the FreeBSD kernel unchecked.  Easy Anti-Cheat's Linux
 * module forks a child for its ptrace self-check, and the child's raw
 * Linux syscalls then ran the FreeBSD syscall with the same number:
 * Linux memfd_create (319) ran FreeBSD's old aio_write, and Linux
 * write (1) ran FreeBSD exit (PLAN.md item 45).  With a copy, they are
 * blocked and Wine's SIGSYS handler emulates them, as in the parent.
 * exec() in the child still drops them (winesud_onexec_old).
 * Called by: do_fork() in kern_fork.c, in the parent's context (curthread
 * = the forking thread), after the child is fully set up and before it
 * first runs.  No locks held, so M_WAITOK is fine.
 */
static void
winesud_fork(void *arg __unused, struct proc *p1, struct proc *p2,
    int flags __unused)
{
	struct winesud_thread *wt;	/* the forking thread's settings */
	struct winesud_thread *nwt;	/* the child's copy */
	struct thread *td2;		/* the child's (only) thread */
	void **rsv;			/* pre-allocated OSD storage */

	/* Only a registered thread forking within its own process. */
	if (curthread->td_proc != p1)
		return;
	wt = osd_thread_get_unlocked(curthread, winesud_osd_slot);
	if (wt == NULL)
		return;				/* not registered: nothing to copy */
	/* The child must use the same clone, or our hook never runs there. */
	if (p2->p_sysent != p1->p_sysent)
		return;
	td2 = FIRST_THREAD_IN_PROC(p2);
	nwt = malloc(sizeof(*nwt), M_WINESUD, M_WAITOK);
	*nwt = *wt;				/* same selector, same ranges */
	rsv = osd_reserve(winesud_osd_slot);	/* cannot fail */
	if (osd_thread_set_reserved(td2, winesud_osd_slot, rsv, nwt) != 0)
		free(nwt, M_WINESUD);		/* child runs unregistered */
}

/* ======================================================================== */
/* /dev/winesud                                                             */
/* ======================================================================== */

/*
 * ioctl() on /dev/winesud.  Every command acts on the CALLING thread only,
 * so the open file itself carries no state and can be closed right away.
 * Called by: the kernel's devfs layer for ioctl(2) on the device.
 */
static int
winesud_ioctl(struct cdev *dev __unused, u_long cmd, caddr_t data,
    int fflag __unused, struct thread *td)
{
	switch (cmd) {
	case WINESUD_IOC_ON:		/* data = struct winesud_args */
		return (winesud_on(td, (const struct winesud_args *)data));
	case WINESUD_IOC_OFF:		/* no data */
		osd_thread_del(td, winesud_osd_slot); /* frees settings */
		return (0);
	case WINESUD_IOC_VERSION:	/* data = uint32_t, filled in */
		*(uint32_t *)data = WINESUD_VERSION;
		return (0);
	default:
		return (ENOTTY);	/* unknown command */
	}
}

/* Device switch: the functions behind /dev/winesud (only ioctl). */
static struct cdevsw winesud_cdevsw = {
	.d_version = D_VERSION,
	.d_ioctl = winesud_ioctl,
	.d_name = "winesud",
};

/* ======================================================================== */
/* Module load / unload                                                     */
/* ======================================================================== */

/*
 * Create /dev/winesud (root:wheel, mode 0666).  Anyone may use it: it only
 * changes what happens to the CALLER's own syscalls, never anyone else's.
 * Called by: winesud_modevent() on load and after a refused unload.
 */
static int
winesud_make_node(void)
{
	struct make_dev_args mda;	/* description of the node */

	make_dev_args_init(&mda);
	mda.mda_devsw = &winesud_cdevsw;
	mda.mda_uid = UID_ROOT;
	mda.mda_gid = GID_WHEEL;
	mda.mda_mode = 0666;
	return (make_dev_s(&mda, &winesud_cdev, "winesud"));
}

/*
 * Are any processes still using one of our clones (or being created, in
 * which case we cannot tell yet)?  If so, the module must stay loaded,
 * because their syscalls call our code.
 * Called by: winesud_modevent() on unload.
 */
static bool
winesud_in_use(void)
{
	struct proc *p;		/* loop variable */
	bool busy = false;	/* result */

	sx_slock(&allproc_lock);	/* the list of all processes */
	FOREACH_PROC_IN_SYSTEM(p) {	/* includes zombies */
		if (p->p_state == PRS_NEW || winesud_is_clone(p->p_sysent)) {
			busy = true;
			break;
		}
	}
	sx_sunlock(&allproc_lock);
	return (busy);
}

/*
 * Called by the kernel on `kldload winesud` / `kldunload winesud`.
 * Load: set up the lock, the per-thread OSD slot and /dev/winesud.
 * Unload: refused (EBUSY) while any process still uses a clone, i.e.
 * while any Wine program that turned dispatch on is still running (or is
 * a zombie not yet reaped by its parent).
 */
static int
winesud_modevent(module_t mod __unused, int type, void *arg __unused)
{
	int error, i;	/* return value, loop counter */

	switch (type) {
	case MOD_LOAD:
		sx_init(&winesud_lock, "winesud");
		winesud_osd_slot = osd_thread_register(winesud_thread_free);
		error = winesud_make_node();
		if (error != 0) {		/* undo everything */
			osd_thread_deregister(winesud_osd_slot);
			sx_destroy(&winesud_lock);
			return (error);
		}
		/* Forked children keep their thread's settings. */
		winesud_fork_tag = EVENTHANDLER_REGISTER(process_fork,
		    winesud_fork, NULL, EVENTHANDLER_PRI_ANY);
		return (0);

	case MOD_UNLOAD:
		/* Stop new WINESUD_IOC_ON calls from switching processes. */
		sx_xlock(&winesud_lock);
		winesud_unloading = true;
		sx_xunlock(&winesud_lock);
		if (winesud_in_use()) {
			sx_xlock(&winesud_lock);
			winesud_unloading = false;	/* keep working */
			sx_xunlock(&winesud_lock);
			return (EBUSY);
		}
		/* No more copies into new children. */
		EVENTHANDLER_DEREGISTER(process_fork, winesud_fork_tag);
		destroy_dev(winesud_cdev);	/* waits for running ioctls */
		/* Frees every thread's settings through winesud_thread_free. */
		osd_thread_deregister(winesud_osd_slot);
		for (i = 0; i < WINESUD_MAX_SV; i++) {	/* free the clones */
			free(winesud_svs[i], M_WINESUD);	/* NULL is ok */
			winesud_svs[i] = NULL;
		}
		sx_destroy(&winesud_lock);
		return (0);

	default:
		return (EOPNOTSUPP);
	}
}

DEV_MODULE(winesud, winesud_modevent, NULL);	/* register with the kernel */
MODULE_VERSION(winesud, WINESUD_VERSION);	/* for MODULE_DEPEND users */
