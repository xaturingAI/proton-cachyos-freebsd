/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * ntsync_test.c - userland checks for the FreeBSD /dev/ntsync module.
 *
 * Every test below makes the same ioctl calls Wine makes, and checks the
 * result against what the Linux ntsync driver returns.  Each test is a
 * small function; main() runs them in order and prints PASS/FAIL.
 *
 * Build and run (module must be loaded: `sudo kldload ./ntsync.ko`):
 *     cc -Wall -I.. -o ntsync_test ntsync_test.c -lpthread
 *     ./ntsync_test
 */

#include <sys/ioctl.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "ntsync.h"

static int failures;

/* Print one check result; counts failures for the exit code. */
#define CHECK(cond) do {						\
	if (cond)							\
		printf("  ok    %s\n", #cond);				\
	else {								\
		printf("  FAIL  %s  (line %d, errno %d %s)\n", #cond,	\
		    __LINE__, errno, strerror(errno));			\
		failures++;						\
	}								\
} while (0)

/* --- small wrappers so the tests read like Wine's code ------------------ */

/* Create objects: the ioctl's return value IS the new object fd. */
static int
create_sem(int dev, uint32_t count, uint32_t max)
{
	struct ntsync_sem_args a = { count, max };
	return (ioctl(dev, NTSYNC_IOC_CREATE_SEM, &a));
}

static int
create_mutex(int dev, uint32_t owner, uint32_t count)
{
	struct ntsync_mutex_args a = { owner, count };
	return (ioctl(dev, NTSYNC_IOC_CREATE_MUTEX, &a));
}

static int
create_event(int dev, int manual, int signaled)
{
	struct ntsync_event_args a = { manual, signaled };
	return (ioctl(dev, NTSYNC_IOC_CREATE_EVENT, &a));
}

/* Absolute CLOCK_MONOTONIC time `ms` milliseconds from now, in ns. */
static uint64_t
deadline_ms(int ms)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec +
	    (uint64_t)ms * 1000000);
}

/*
 * Wait like Wine's linux_wait_objs(): returns the ioctl result and stores
 * the reported index in *index.  timeout_ms < 0 means "forever".
 */
static int
wait_objs(int dev, int all, const uint32_t *fds, uint32_t count,
    uint32_t owner, uint32_t alert, int timeout_ms, uint32_t *index)
{
	struct ntsync_wait_args a;
	int ret;

	memset(&a, 0, sizeof(a));
	a.timeout = timeout_ms < 0 ? UINT64_MAX : deadline_ms(timeout_ms);
	a.objs = (uintptr_t)fds;
	a.count = count;
	a.owner = owner;
	a.alert = alert;
	a.index = ~0u;
	ret = ioctl(dev, all ? NTSYNC_IOC_WAIT_ALL : NTSYNC_IOC_WAIT_ANY, &a);
	if (index != NULL)
		*index = a.index;
	return (ret);
}

/* --- tests ------------------------------------------------------------- */

/* Semaphore: create, read, take units by waiting, release, overflow. */
static void
test_semaphore(int dev)
{
	struct ntsync_sem_args sa;
	uint32_t fd, idx, n;

	printf("semaphore\n");
	CHECK(create_sem(dev, 3, 2) < 0 && errno == EINVAL); /* count > max */
	fd = create_sem(dev, 2, 2);
	CHECK((int)fd >= 0);

	CHECK(wait_objs(dev, 0, &fd, 1, 1, 0, 0, &idx) == 0 && idx == 0);
	CHECK(wait_objs(dev, 0, &fd, 1, 1, 0, 0, &idx) == 0);
	/* count is now 0: a zero timeout must time out. */
	CHECK(wait_objs(dev, 0, &fd, 1, 1, 0, 0, &idx) < 0 && errno == ETIMEDOUT);

	n = 1;
	CHECK(ioctl(fd, NTSYNC_IOC_SEM_RELEASE, &n) == 0 && n == 0); /* prev 0 */
	n = 5;
	CHECK(ioctl(fd, NTSYNC_IOC_SEM_RELEASE, &n) < 0 && errno == EOVERFLOW);
	CHECK(ioctl(fd, NTSYNC_IOC_SEM_READ, &sa) == 0 && sa.count == 1 &&
	    sa.max == 2);
	close(fd);
}

/* Mutex: recursion, wrong-owner unlock, abandoned mutex + its index. */
static void
test_mutex(int dev)
{
	struct ntsync_mutex_args ma;
	uint32_t fds[2], idx, owner;

	printf("mutex\n");
	CHECK(create_mutex(dev, 0, 1) < 0 && errno == EINVAL); /* inconsistent */
	fds[0] = create_event(dev, 0, 0);	/* never signaled */
	fds[1] = create_mutex(dev, 0, 0);
	CHECK((int)fds[1] >= 0);

	/* Thread 123 takes it twice (recursion), thread 456 cannot. */
	CHECK(wait_objs(dev, 0, &fds[1], 1, 123, 0, 0, NULL) == 0);
	CHECK(wait_objs(dev, 0, &fds[1], 1, 123, 0, 0, NULL) == 0);
	CHECK(wait_objs(dev, 0, &fds[1], 1, 456, 0, 0, NULL) < 0 &&
	    errno == ETIMEDOUT);

	ma.owner = 456;
	CHECK(ioctl(fds[1], NTSYNC_IOC_MUTEX_UNLOCK, &ma) < 0 && errno == EPERM);
	ma.owner = 123;
	CHECK(ioctl(fds[1], NTSYNC_IOC_MUTEX_UNLOCK, &ma) == 0 && ma.count == 2);

	/* Owner 123 "dies": the next waiter gets EOWNERDEAD with the index. */
	owner = 123;
	CHECK(ioctl(fds[1], NTSYNC_IOC_MUTEX_KILL, &owner) == 0);
	CHECK(ioctl(fds[1], NTSYNC_IOC_MUTEX_READ, &ma) < 0 &&
	    errno == EOWNERDEAD);
	CHECK(wait_objs(dev, 0, fds, 2, 456, 0, 0, &idx) < 0 &&
	    errno == EOWNERDEAD && idx == 1);	/* index must survive the error */
	CHECK(ioctl(fds[1], NTSYNC_IOC_MUTEX_READ, &ma) == 0 &&
	    ma.owner == 456 && ma.count == 1);
	close(fds[0]);
	close(fds[1]);
}

/* Events: auto vs manual reset, set/reset previous state. */
static void
test_event(int dev)
{
	struct ntsync_event_args ea;
	uint32_t ev, prev;

	printf("event\n");
	ev = create_event(dev, 0, 1);		/* auto-reset, signaled */
	CHECK(wait_objs(dev, 0, &ev, 1, 1, 0, 0, NULL) == 0);
	CHECK(wait_objs(dev, 0, &ev, 1, 1, 0, 0, NULL) < 0 && errno == ETIMEDOUT);
	CHECK(ioctl(ev, NTSYNC_IOC_EVENT_SET, &prev) == 0 && prev == 0);
	CHECK(ioctl(ev, NTSYNC_IOC_EVENT_RESET, &prev) == 0 && prev == 1);
	close(ev);

	ev = create_event(dev, 1, 1);		/* manual-reset, signaled */
	CHECK(wait_objs(dev, 0, &ev, 1, 1, 0, 0, NULL) == 0);
	CHECK(wait_objs(dev, 0, &ev, 1, 1, 0, 0, NULL) == 0); /* still set */
	CHECK(ioctl(ev, NTSYNC_IOC_EVENT_READ, &ea) == 0 && ea.manual == 1 &&
	    ea.signaled == 1);
	close(ev);
}

/* WAIT_ALL: only succeeds when every object is available at once. */
static void
test_wait_all(int dev)
{
	uint32_t fds[2], n = 1, idx;

	printf("wait-all\n");
	fds[0] = create_sem(dev, 1, 1);
	fds[1] = create_sem(dev, 0, 1);
	CHECK(wait_objs(dev, 1, fds, 2, 1, 0, 0, NULL) < 0 && errno == ETIMEDOUT);
	ioctl(fds[1], NTSYNC_IOC_SEM_RELEASE, &n);
	CHECK(wait_objs(dev, 1, fds, 2, 1, 0, 0, &idx) == 0 && idx == 0);
	/* Same object twice in WAIT_ALL is invalid. */
	fds[1] = fds[0];
	CHECK(wait_objs(dev, 1, fds, 2, 1, 0, 0, NULL) < 0 && errno == EINVAL);
	close(fds[0]);
}

/* Alert object: index == count means "woken by the alert". */
static void
test_alert(int dev)
{
	uint32_t ev, alert, idx;

	printf("alert\n");
	ev = create_event(dev, 0, 0);
	alert = create_event(dev, 0, 1);
	CHECK(wait_objs(dev, 0, &ev, 1, 1, alert, 0, &idx) == 0 && idx == 1);
	close(ev);
	close(alert);
}

/* --- cross-thread wake-ups --------------------------------------------- */

struct waiter_arg {
	int dev;
	uint32_t fd;
	int ret;
	int err;
};

/* Thread body: block on one object for up to 2 s, remember the result. */
static void *
waiter_thread(void *p)
{
	struct waiter_arg *w = p;

	w->ret = wait_objs(w->dev, 0, &w->fd, 1, 77, 0, 2000, NULL);
	w->err = errno;
	return (NULL);
}

/*
 * A thread sleeping in the kernel must be woken by SET from another thread,
 * and PULSE must wake a sleeper even though the event ends up reset.
 */
static void
test_wakeup(int dev)
{
	struct waiter_arg w;
	pthread_t t;
	uint32_t prev;
	struct ntsync_event_args ea;

	printf("cross-thread wake-up\n");
	w.dev = dev;
	w.fd = create_event(dev, 0, 0);
	pthread_create(&t, NULL, waiter_thread, &w);
	usleep(100000);				/* let it fall asleep */
	ioctl(w.fd, NTSYNC_IOC_EVENT_SET, &prev);
	pthread_join(t, NULL);
	CHECK(w.ret == 0);

	pthread_create(&t, NULL, waiter_thread, &w);
	usleep(100000);
	ioctl(w.fd, NTSYNC_IOC_EVENT_PULSE, &prev);
	pthread_join(t, NULL);
	CHECK(w.ret == 0);			/* pulse reached the sleeper */
	CHECK(ioctl(w.fd, NTSYNC_IOC_EVENT_READ, &ea) == 0 && ea.signaled == 0);

	/* Nobody signals: the 2 s timeout must fire with ETIMEDOUT. */
	pthread_create(&t, NULL, waiter_thread, &w);
	pthread_join(t, NULL);
	CHECK(w.ret < 0 && w.err == ETIMEDOUT);
	close(w.fd);
}

/* --- more cross-thread cases ---------------------------------------------- */

/* Arguments/result for a thread that does one arbitrary wait. */
struct multi_arg {
	int dev;
	int all;		/* WAIT_ALL? */
	uint32_t fds[2];
	uint32_t count;
	uint32_t owner;		/* Windows thread id to wait as */
	int ret, err;
	uint32_t index;
};

/* Thread body: wait on m->fds for up to 2 s, remember result and index. */
static void *
multi_waiter(void *p)
{
	struct multi_arg *m = p;

	m->ret = wait_objs(m->dev, m->all, m->fds, m->count, m->owner, 0, 2000,
	    &m->index);
	m->err = errno;
	return (NULL);
}

/*
 * Mutex hand-off: thread 2 sleeps on a mutex owned by thread 1; when
 * thread 1 unlocks it, thread 2 must wake up AS THE NEW OWNER (the kernel
 * acquires it on the sleeper's behalf, see "hand-off" in ntsync.c).
 */
static void
test_mutex_handoff(int dev)
{
	struct ntsync_mutex_args ma;
	struct multi_arg m = { .dev = dev, .count = 1, .owner = 2 };
	pthread_t t;

	printf("cross-thread mutex hand-off\n");
	m.fds[0] = create_mutex(dev, 1, 1);		/* owned by thread 1 */
	pthread_create(&t, NULL, multi_waiter, &m);
	usleep(100000);
	ma.owner = 1;
	CHECK(ioctl(m.fds[0], NTSYNC_IOC_MUTEX_UNLOCK, &ma) == 0 && ma.count == 1);
	pthread_join(t, NULL);
	CHECK(m.ret == 0 && m.index == 0);
	CHECK(ioctl(m.fds[0], NTSYNC_IOC_MUTEX_READ, &ma) == 0 &&
	    ma.owner == 2 && ma.count == 1);
	close(m.fds[0]);
}

/*
 * WAIT_ALL sleeper: signaling only one of two objects must NOT wake it;
 * signaling the second must wake it and consume both.
 */
static void
test_wait_all_sleep(int dev)
{
	struct multi_arg m = { .dev = dev, .all = 1, .count = 2, .owner = 5 };
	struct ntsync_sem_args sa;
	struct ntsync_event_args ea;
	uint32_t n = 1, prev;
	pthread_t t;

	printf("cross-thread wait-all\n");
	m.fds[0] = create_event(dev, 0, 0);	/* auto-reset, not set */
	m.fds[1] = create_sem(dev, 0, 5);
	pthread_create(&t, NULL, multi_waiter, &m);
	usleep(100000);
	ioctl(m.fds[0], NTSYNC_IOC_EVENT_SET, &prev);
	usleep(100000);
	/* Only one of two is signaled: the event must still be set. */
	CHECK(ioctl(m.fds[0], NTSYNC_IOC_EVENT_READ, &ea) == 0 && ea.signaled == 1);
	ioctl(m.fds[1], NTSYNC_IOC_SEM_RELEASE, &n);
	pthread_join(t, NULL);
	CHECK(m.ret == 0 && m.index == 0);
	/* Both consumed: event auto-reset, semaphore back to 0. */
	CHECK(ioctl(m.fds[0], NTSYNC_IOC_EVENT_READ, &ea) == 0 && ea.signaled == 0);
	CHECK(ioctl(m.fds[1], NTSYNC_IOC_SEM_READ, &sa) == 0 && sa.count == 0);
	close(m.fds[0]);
	close(m.fds[1]);
}

/*
 * Timeouts: a REALTIME (wall clock) deadline 200 ms ahead must time out
 * after roughly 200 ms, and a zero timeout must return immediately.
 */
static void
test_timeouts(int dev)
{
	struct ntsync_wait_args a;
	struct timespec t0, t1, now;
	uint32_t ev;
	long ms;
	int i;

	printf("timeouts\n");
	ev = create_event(dev, 0, 0);

	memset(&a, 0, sizeof(a));
	clock_gettime(CLOCK_REALTIME, &now);
	a.timeout = (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec + 200000000;
	a.flags = NTSYNC_WAIT_REALTIME;
	a.objs = (uintptr_t)&ev;
	a.count = 1;
	a.owner = 1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	CHECK(ioctl(dev, NTSYNC_IOC_WAIT_ANY, &a) < 0 && errno == ETIMEDOUT);
	clock_gettime(CLOCK_MONOTONIC, &t1);
	ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
	printf("        realtime wait took %ld ms (want ~200)\n", ms);
	CHECK(ms >= 180 && ms < 1000);

	/* 10000 zero-timeout polls: should take a few ms, not seconds. */
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (i = 0; i < 10000; i++)
		wait_objs(dev, 0, &ev, 1, 1, 0, 0, NULL);
	clock_gettime(CLOCK_MONOTONIC, &t1);
	ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
	printf("        10000 zero-timeout polls took %ld ms\n", ms);
	CHECK(ms < 1000);
	close(ev);
}

int
main(void)
{
	int dev, bad;

	dev = open("/dev/ntsync", O_RDONLY | O_CLOEXEC);
	if (dev < 0) {
		perror("open /dev/ntsync (is the module loaded?)");
		return (2);
	}

	test_semaphore(dev);
	test_mutex(dev);
	test_event(dev);
	test_wait_all(dev);
	test_alert(dev);
	test_wakeup(dev);
	test_mutex_handoff(dev);
	test_wait_all_sleep(dev);
	test_timeouts(dev);

	/* A random fd that is not an ntsync object must be rejected. */
	printf("misc\n");
	bad = open("/dev/null", O_RDONLY);
	CHECK(wait_objs(dev, 0, (uint32_t *)&bad, 1, 1, 0, 0, NULL) < 0 &&
	    errno == EINVAL);

	close(dev);
	printf(failures ? "\n%d FAILURE(S)\n" : "\nALL TESTS PASSED\n", failures);
	return (failures ? 1 : 0);
}
