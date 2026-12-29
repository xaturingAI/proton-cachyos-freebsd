/*
 * winesud_test.c - userland tests for /dev/winesud.  Does what Wine does:
 * registers a thread with a selector byte and "always allowed" ranges
 * (every shared library, like libc/libsys/libthr), then runs raw `syscall`
 * instructions from this program's own code, which is NOT in the ranges.
 *
 *   cc -Wall -O1 -I.. -o winesud_test winesud_test.c -lpthread && ./winesud_test
 *
 * Needs winesud.ko loaded.  Prints PASS/FAIL per test; exit code = #fails.
 */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "winesud.h"

static int fails;
#define CHECK(cond, name) do { \
	if (cond) printf("PASS %s\n", name); \
	else { printf("FAIL %s (line %d)\n", name, __LINE__); fails++; } \
} while (0)

/* Selector byte, like Wine's TEB->...->syscall_dispatch (one per thread). */
static __thread volatile char selector = WINESUD_SELECTOR_ALLOW;

/* What the SIGSYS handler saw. */
static volatile int got_sigsys, got_code, got_trapno;
static volatile uint64_t got_rax, got_addr, got_r10, got_rcx, got_r11, got_rip;

/* Address of the `syscall` instruction in raw_syscall() below. */
extern char raw_syscall_insn[];

/*
 * A raw syscall from this program's own code (as anti-cheat code does).
 * Returns %rax after the instruction.
 */
static __attribute__((noinline)) uint64_t
raw_syscall(uint64_t nr)
{
	uint64_t rax = nr;
	__asm__ volatile(".globl raw_syscall_insn\n"
	    "raw_syscall_insn: syscall"
	    : "+a"(rax) : : "rcx", "r11", "rdx", "memory", "cc");
	return (rax);
}

/* Address of the `syscall` in raw_syscall_r10() below. */
extern char raw_syscall_r10_insn[];

/*
 * Like raw_syscall(), but with a known value in %r10 (the first NT
 * argument / fourth Linux argument), to check the handler sees it.
 */
static __attribute__((noinline)) uint64_t
raw_syscall_r10(uint64_t nr, uint64_t r10val)
{
	uint64_t rax = nr;
	register uint64_t r10 __asm__("r10") = r10val;
	__asm__ volatile(".globl raw_syscall_r10_insn\n"
	    "raw_syscall_r10_insn: syscall"
	    : "+a"(rax), "+r"(r10) : : "rcx", "r11", "rdx", "memory", "cc");
	return (rax);
}

/*
 * SIGSYS handler: records what it saw and "emulates" the syscall by
 * putting 0x1234 into %rax, the way Wine's handler would put the NT
 * status there.
 */
static void
sigsys_handler(int sig, siginfo_t *si, void *ctx)
{
	ucontext_t *uc = ctx;

	got_sigsys++;
	got_code = si->si_code;
	got_trapno = si->si_trapno;
	got_addr = (uint64_t)si->si_addr;
	got_rax = uc->uc_mcontext.mc_rax;
	got_r10 = uc->uc_mcontext.mc_r10;
	got_rcx = uc->uc_mcontext.mc_rcx;
	got_r11 = uc->uc_mcontext.mc_r11;
	got_rip = uc->uc_mcontext.mc_rip;
	uc->uc_mcontext.mc_rax = 0x1234;
}

/* Collect the code ranges of every loaded shared object except the program. */
static struct winesud_args args;
static int
add_range(struct dl_phdr_info *info, size_t size, void *data)
{
	int *first = data;
	uint64_t lo = UINT64_MAX, hi = 0;

	if (*first) { *first = 0; return (0); }	/* skip the program itself */
	for (int i = 0; i < info->dlpi_phnum; i++) {
		const Elf_Phdr *ph = &info->dlpi_phdr[i];
		if (ph->p_type != PT_LOAD || !(ph->p_flags & PF_X))
			continue;
		if (info->dlpi_addr + ph->p_vaddr < lo) lo = info->dlpi_addr + ph->p_vaddr;
		if (info->dlpi_addr + ph->p_vaddr + ph->p_memsz > hi)
			hi = info->dlpi_addr + ph->p_vaddr + ph->p_memsz;
	}
	if (hi > lo && args.nranges < WINESUD_MAX_RANGES) {
		args.ranges[args.nranges].start = lo;
		args.ranges[args.nranges].len = hi - lo;
		args.nranges++;
	}
	return (0);
}

static int devfd;

static int
enable_this_thread(void)
{
	return (ioctl(devfd, WINESUD_IOC_ON, &args));
}

/* Thread body: an unregistered thread in the same process. */
static void *
other_thread(void *arg)
{
	*(uint64_t *)arg = raw_syscall(SYS_getpid);
	return (NULL);
}

static double
now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (ts.tv_sec + ts.tv_nsec / 1e9);
}

int
main(void)
{
	struct sigaction sa;
	uint32_t ver = 0;
	uint64_t r;
	pid_t pid = getpid();
	int first = 1;

	devfd = open("/dev/winesud", O_RDWR);
	if (devfd < 0) { perror("open /dev/winesud (is winesud.ko loaded?)"); return (1); }
	CHECK(ioctl(devfd, WINESUD_IOC_VERSION, &ver) == 0 && ver == WINESUD_VERSION, "version");

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = sigsys_handler;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGSYS, &sa, NULL);

	dl_iterate_phdr(add_range, &first);
	args.selector = (uint64_t)(uintptr_t)&selector;
	printf("allowed ranges: %u\n", args.nranges);

	/* Bad arguments are refused. */
	{
		struct winesud_args bad = args;
		bad.flags = 1;
		CHECK(ioctl(devfd, WINESUD_IOC_ON, &bad) == -1, "rejects flags");
		bad = args; bad.nranges = WINESUD_MAX_RANGES + 1;
		CHECK(ioctl(devfd, WINESUD_IOC_ON, &bad) == -1, "rejects nranges");
	}

	/* 1. Before ON: a raw syscall just runs. */
	CHECK(raw_syscall(SYS_getpid) == (uint64_t)pid, "off: raw syscall runs");

	CHECK(enable_this_thread() == 0, "ioctl ON");

	/* 2. ON + ALLOW: still runs. */
	selector = WINESUD_SELECTOR_ALLOW;
	CHECK(raw_syscall(SYS_getpid) == (uint64_t)pid, "allow: raw syscall runs");

	/* 3. ON + BLOCK: blocked, SIGSYS with registers intact. */
	selector = WINESUD_SELECTOR_BLOCK;
	got_sigsys = 0;
	r = raw_syscall(0x0f);		/* Windows NtClose; FreeBSD chmod */
	selector = WINESUD_SELECTOR_ALLOW;
	CHECK(got_sigsys == 1, "block: SIGSYS delivered once");
	CHECK(got_code == WINESUD_SI_CODE, "block: si_code");
	CHECK(got_trapno == 0x0f, "block: si_trapno = number");
	CHECK(got_rax == 0x0f, "block: %rax preserved");
	CHECK(got_addr == (uint64_t)raw_syscall_insn, "block: si_addr = insn");
	CHECK(r == 0x1234, "block: handler's %rax returned");

	/* 3b. %r10 is reported correctly, %rcx/%r11 as `syscall` left them.
	 * (FreeBSD's syscall entry keeps the user %r10 in tf_rcx; winesud
	 * must move it back, or Wine reads a stale first NT argument.) */
	selector = WINESUD_SELECTOR_BLOCK;
	got_sigsys = 0;
	r = raw_syscall_r10(0x50, 0xffffffffffffffffULL);	/* NtProtectVirtualMemory(-1, ...) */
	selector = WINESUD_SELECTOR_ALLOW;
	CHECK(got_sigsys == 1, "r10: SIGSYS delivered");
	CHECK(got_r10 == 0xffffffffffffffffULL, "r10: handler sees the real %r10");
	CHECK(got_rip == (uint64_t)raw_syscall_r10_insn + 2, "r10: rip after the insn");
	CHECK(got_rcx == got_rip, "r10: %rcx = return rip, as the CPU sets it");
	CHECK((got_r11 & 0x2) != 0, "r10: %r11 = rflags (bit 1 always set)");
	selector = WINESUD_SELECTOR_BLOCK;
	got_sigsys = 0;
	r = raw_syscall_r10(0x50, 0x1122334455667788ULL);
	selector = WINESUD_SELECTOR_ALLOW;
	CHECK(got_r10 == 0x1122334455667788ULL, "r10: second value also correct");

	/* 4. BLOCK, but libc calls still work (they are in allowed ranges). */
	selector = WINESUD_SELECTOR_BLOCK;
	got_sigsys = 0;
	r = getpid();
	write(STDOUT_FILENO, "", 0);
	selector = WINESUD_SELECTOR_ALLOW;
	CHECK(r == (uint64_t)pid && got_sigsys == 0, "block: libc syscalls allowed");

	/* 5. Other, unregistered threads are not affected. */
	{
		pthread_t t;
		uint64_t res = 0;
		selector = WINESUD_SELECTOR_BLOCK;	/* ours; theirs is separate */
		got_sigsys = 0;
		pthread_create(&t, NULL, other_thread, &res);
		pthread_join(t, NULL);
		selector = WINESUD_SELECTOR_ALLOW;
		CHECK(res == (uint64_t)pid && got_sigsys == 0, "other thread unaffected");
	}

	/*
	 * 6. fork: the child's thread inherits the settings (EAC's forked
	 * child makes raw Linux syscalls, PLAN.md 45): with BLOCK its raw
	 * syscall gets SIGSYS; with ALLOW it runs; exec still works.
	 */
	{
		pid_t c;
		int st = 0;
		selector = WINESUD_SELECTOR_BLOCK;
		c = fork();				/* libc: allowed range */
		if (c == 0) {
			got_sigsys = 0;
			if (raw_syscall(SYS_getpid) != 0x1234 || got_sigsys != 1)
				_exit(2);		/* not blocked in the child */
			selector = WINESUD_SELECTOR_ALLOW;
			if (raw_syscall(SYS_getpid) != (uint64_t)getpid())
				_exit(4);
			execl("/usr/bin/true", "true", (char *)NULL);
			_exit(3);
		}
		selector = WINESUD_SELECTOR_ALLOW;
		waitpid(c, &st, 0);
		CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
		    "fork child inherits blocking, exec fine");
	}

	/* 7. Cost: 1M libc getpid() calls with dispatch on (selector BLOCK). */
	{
		double t0, t1;
		selector = WINESUD_SELECTOR_BLOCK;
		t0 = now();
		for (int i = 0; i < 1000000; i++) syscall(SYS_getpid);
		t1 = now();
		selector = WINESUD_SELECTOR_ALLOW;
		printf("info: 1M syscalls with dispatch on: %.0f ns each\n", (t1 - t0) * 1000);
	}

	/* 8. OFF: raw syscalls run again even with BLOCK. */
	CHECK(ioctl(devfd, WINESUD_IOC_OFF) == 0, "ioctl OFF");
	selector = WINESUD_SELECTOR_BLOCK;
	got_sigsys = 0;
	r = raw_syscall(SYS_getpid);
	selector = WINESUD_SELECTOR_ALLOW;
	CHECK(r == (uint64_t)pid && got_sigsys == 0, "off again: raw syscall runs");

	printf("%s: %d failure(s)\n", fails ? "FAILED" : "ALL PASSED", fails);
	return (fails);
}
