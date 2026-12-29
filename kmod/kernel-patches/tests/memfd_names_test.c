/*
 * Test for kmod/kernel-patches/patch-memfd-names.diff and patch-linprocfs-maps-dev.diff
 * (Hearth PLAN 88).  Run on the patched kernel:
 *   cc -o memfd_names_test memfd_names_test.c && ./memfd_names_test
 * Checks:
 *  1. memfd_create("hearth-test"): fcntl(F_KINFO) on our own fd reports
 *     kf_path "memfd:hearth-test" (stock kernel: "");
 *  2. a child process reads the parent's fd table (sysctl
 *     KERN_PROC_FILEDESC, what procstat -f uses) and finds the same name:
 *     the point of the patch (after exec, or from another process);
 *  3. the parent mmaps the memfd: KERN_PROC_VMMAP (procstat -v) reports
 *     kve_path "memfd:hearth-test" for that range (stock: "anon"... or "");
 *  4. memfd_create("") and shm_open(SHM_ANON): no name, kf_path "";
 *  5. linprocfs (/compat/linux/proc/<pid>/maps, if mounted): the line of a
 *     mapped file shows the file's device as major:minor, not 00:00.
 */
#include <sys/param.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int ok = 1;
static void check(const char *what, int cond, const char *got)
{
	printf("%-60s %s (%s)\n", what, cond ? "ok" : "FAIL", got);
	ok &= cond;
}

/* kf_path of fd `fd` in process `pid`, from the kernel's file table */
static int path_of(pid_t pid, int fd, char *out, size_t size)
{
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_FILEDESC, pid };
	size_t len = 0;
	char *buf, *p;
	int found = 0;

	if (sysctl(mib, 4, NULL, &len, NULL, 0) == -1) return 0;
	len = len * 4 / 3;
	if (!(buf = malloc(len)) || sysctl(mib, 4, buf, &len, NULL, 0) == -1) return 0;
	for (p = buf; p < buf + len; ) {
		struct kinfo_file *kf = (struct kinfo_file *)p;
		if (kf->kf_structsize <= 0) break;
		if (kf->kf_fd == fd) { snprintf(out, size, "%s", kf->kf_path); found = 1; break; }
		p += kf->kf_structsize;
	}
	free(buf);
	return found;
}

int main(void)
{
	struct kinfo_file kf;
	char b[PATH_MAX], want[64];
	int fd, fd0, fdanon, p[2];
	pid_t parent = getpid(), child;
	void *m;

	/* 1 */
	fd = memfd_create("hearth-test", 0);
	ftruncate(fd, 65536);
	memset(&kf, 0, sizeof(kf));
	kf.kf_structsize = sizeof(kf);
	fcntl(fd, F_KINFO, &kf);
	check("1. F_KINFO of our memfd: memfd:hearth-test", !strcmp(kf.kf_path, "memfd:hearth-test"), kf.kf_path);

	/* 3 (before the child, so the mapping exists) */
	m = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);

	/* 2 */
	pipe(p);
	if (!(child = fork())) {
		char r[PATH_MAX] = "";
		path_of(parent, fd, r, sizeof(r));
		write(p[1], r, strlen(r) + 1);
		_exit(0);
	}
	memset(b, 0, sizeof(b));
	read(p[0], b, sizeof(b) - 1);
	waitpid(child, NULL, 0);
	check("2. another process sees the name (KERN_PROC_FILEDESC)", !strcmp(b, "memfd:hearth-test"), b);

	{
		int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, getpid() };
		size_t len = 0;
		char *buf, *q;
		b[0] = 0;
		sysctl(mib, 4, NULL, &len, NULL, 0);
		len = len * 4 / 3;
		buf = malloc(len);
		sysctl(mib, 4, buf, &len, NULL, 0);
		for (q = buf; q < buf + len; ) {
			struct kinfo_vmentry *kve = (struct kinfo_vmentry *)q;
			if (kve->kve_structsize <= 0) break;
			if (kve->kve_start == (uint64_t)(uintptr_t)m) snprintf(b, sizeof(b), "%s", kve->kve_path);
			q += kve->kve_structsize;
		}
		free(buf);
		check("3. KERN_PROC_VMMAP of the mapping: memfd:hearth-test", !strcmp(b, "memfd:hearth-test"), b);
	}

	/* 4 */
	fd0 = memfd_create("", 0);
	fdanon = shm_open(SHM_ANON, O_RDWR, 0600);
	b[0] = 0; path_of(getpid(), fd0, b, sizeof(b));
	snprintf(want, sizeof(want), "%s", b);
	b[0] = 0; path_of(getpid(), fdanon, b, sizeof(b));
	snprintf(want + strlen(want), sizeof(want) - strlen(want), " | %s", b);
	check("4. unnamed memfd and SHM_ANON: no name", !strcmp(want, "memfd: | ") || !strcmp(want, " | "), want);

	/* 5 */
	{
		struct stat st;
		char path[64], line[512];
		FILE *f;
		int ffd = open("/bin/sh", O_RDONLY), found = 0;
		void *fm = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, ffd, 0);
		fstat(ffd, &st);
		snprintf(path, sizeof(path), "/compat/linux/proc/%d/maps", (int)getpid());
		if (!(f = fopen(path, "r"))) {
			printf("5. linprocfs not mounted: skipped\n");
		} else {
			b[0] = 0;
			while (fgets(line, sizeof(line), f)) {
				unsigned long a;
				if (sscanf(line, "%lx-", &a) == 1 && a == (unsigned long)(uintptr_t)fm) {
					snprintf(b, sizeof(b), "%.*s", (int)strcspn(line, "\n"), line);
					found = 1;
				}
			}
			fclose(f);
			check("5. linprocfs maps: a mapped file's device is not 00:00",
			    found && !strstr(b, " 00:00 "), b);
		}
	}

	puts(ok ? "PASS" : "FAIL");
	return !ok;
}
