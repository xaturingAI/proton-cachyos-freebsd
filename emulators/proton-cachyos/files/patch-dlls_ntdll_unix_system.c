--- dlls/ntdll/unix/system.c.orig	2026-12-13 22:41:15 UTC
+++ dlls/ntdll/unix/system.c
@@ -37,6 +37,9 @@
 #include <sys/time.h>
 #include <time.h>
 #include <dirent.h>
+#ifdef __linux__
+# include <sched.h>
+#endif
 #ifdef HAVE_SYS_PARAM_H
 # include <sys/param.h>
 #endif
@@ -81,6 +84,10 @@
 #include "ddk/wdm.h"
 #include "wine/asm.h"
 #include "unix_private.h"
+#if defined(__FreeBSD__) || defined(__FreeBSD_kernel__)
+#include <vm/vm_param.h>   /* struct xswdev (vm.swap_info) */
+#include <sys/resource.h>  /* CPUSTATES, CP_IDLE */
+#endif
 #include "wine/debug.h"
 
 WINE_DEFAULT_DEBUG_CHANNEL(ntdll);
@@ -841,6 +848,7 @@ void init_shared_data_cpuinfo( KUSER_SHARED_DATA *data
 
 #endif /* End architecture specific feature detection for CPUs */
 
+#ifdef __linux__
 static void fill_performance_core_info(void);
 static BOOL sysfs_parse_bitmap(const char *filename, ULONG_PTR *mask);
 
@@ -855,6 +863,140 @@ static ULONG popcount( ULONG val )
 #endif
 }
 
+#if defined(__linux__) && (defined(__i386__) || defined(__x86_64__))
+
+struct tsc_sample
+{
+    ULONGLONG tsc;
+    ULONGLONG ns;
+};
+
+/* read the TSC of a given CPU together with the kernel's monotonic clock */
+static BOOL sample_cpu_tsc( unsigned int cpu, struct tsc_sample *sample )
+{
+    static const unsigned int attempts = 16;  /* readings per CPU, not the number of CPUs */
+    ULONGLONG start, end, best = ~(ULONGLONG)0;
+    struct timespec ts;
+    unsigned int i, low, high;
+    cpu_set_t set;
+
+    CPU_ZERO( &set );
+    CPU_SET( cpu, &set );
+    if (sched_setaffinity( 0, sizeof(set), &set )) return FALSE;
+
+    /* keep the read with the shortest window, the others may have been interrupted */
+    for (i = 0; i < attempts; i++)
+    {
+        if (clock_gettime( CLOCK_MONOTONIC_RAW, &ts )) return FALSE;
+        start = ts.tv_sec * (ULONGLONG)1000000000 + ts.tv_nsec;
+        __asm__ __volatile__( "lfence; rdtsc; lfence" : "=a" (low), "=d" (high) );
+        if (clock_gettime( CLOCK_MONOTONIC_RAW, &ts )) return FALSE;
+        end = ts.tv_sec * (ULONGLONG)1000000000 + ts.tv_nsec;
+        if (end - start >= best) continue;
+        best = end - start;
+        sample->tsc = ((ULONGLONG)high << 32) | low;
+        sample->ns = start + best / 2;
+    }
+    return TRUE;
+}
+
+static BOOL needs_synced_tsc(void)
+{
+    static const char * const names[] =
+    {
+        "MW2CR.exe",         /* Call of Duty: Modern Warfare 2 Campaign Remastered */
+        "h1_sp64_ship.exe",  /* Call of Duty: Modern Warfare Remastered, campaign */
+        "iw7_ship.exe",      /* Call of Duty: Infinite Warfare */
+    };
+    const char *env_str, *name, *p;
+    unsigned int i;
+
+    if ((env_str = getenv( "WINE_AVOID_UNSYNCED_TSC_CPUS" ))) return atoi( env_str ) != 0;
+
+    if (main_argc < 2) return FALSE;
+    for (name = p = main_argv[1]; *p; p++) if (*p == '\\' || *p == '/') name = p + 1;
+    for (i = 0; i < ARRAY_SIZE(names); i++) if (!strcasecmp( name, names[i] )) return TRUE;
+    return FALSE;
+}
+
+/* The firmware of some laptops starts the TSC of one CPU seconds apart from the others. The
+ * kernel notices and stops using the TSC, but a game that executes RDTSC itself sees the time
+ * jump whenever one of its threads moves to or from that CPU. Hide such CPUs from the process,
+ * the same way WINE_CPU_TOPOLOGY does. */
+static void avoid_unsynced_tsc_cpus(void)
+{
+    static const LONGLONG max_skew = 100000;  /* ns, far above the error of the measurement */
+    struct tsc_sample samples[MAXIMUM_PROCESSORS], last;
+    ULONG_PTR siblings[MAXIMUM_PROCESSORS];
+    LONGLONG skew[MAXIMUM_PROCESSORS];
+    unsigned int i, j, n, count = 0, best = 0, best_count = 0, cpus[MAXIMUM_PROCESSORS];
+    double cycles_per_ns;
+    cpu_set_t old_set;
+    char name[MAX_PATH];
+    BOOL ret;
+
+    if (!needs_synced_tsc()) return;
+    if (kernel_clocksource_is_tsc()) return;  /* the kernel checked that they are in sync */
+    if (sched_getaffinity( 0, sizeof(old_set), &old_set )) return;
+
+    /* Check every CPU that can be used, not only the inherited affinity: the parent process may
+     * hide some of them already, but its mapping is not inherited. */
+    for (i = 0; i < MAXIMUM_PROCESSORS; i++) if (sample_cpu_tsc( i, &samples[count] )) cpus[count++] = i;
+    /* read the first CPU again at the end, to get the frequency of the TSC */
+    ret = count && sample_cpu_tsc( cpus[0], &last );
+    sched_setaffinity( 0, sizeof(old_set), &old_set );
+    if (count < 3) return;  /* no majority to tell which one is wrong */
+    if (!ret || last.ns <= samples[0].ns || last.tsc <= samples[0].tsc) return;
+
+    cycles_per_ns = (double)(last.tsc - samples[0].tsc) / (last.ns - samples[0].ns);
+    for (i = 0; i < count; i++)
+        skew[i] = (LONGLONG)(samples[i].tsc - samples[0].tsc) / cycles_per_ns
+                  - (LONGLONG)(samples[i].ns - samples[0].ns);
+
+    /* find the largest group of CPUs that agree with each other */
+    for (i = 0; i < count; i++)
+    {
+        for (j = n = 0; j < count; j++) if (llabs( skew[i] - skew[j] ) <= max_skew) n++;
+        if (n > best_count)
+        {
+            best = i;
+            best_count = n;
+        }
+    }
+    if (best_count == count || best_count * 2 <= count) return;
+
+    for (i = n = 0; i < count; i++)
+    {
+        if (llabs( skew[i] - skew[best] ) > max_skew)
+        {
+            ERR( "HACK: not using CPU %u, its TSC is %d us apart from the others.\n",
+                 cpus[i], (int)((skew[i] - skew[best]) / 1000) );
+            continue;
+        }
+        snprintf( name, sizeof(name), "/sys/devices/system/cpu/cpu%u/topology/thread_siblings", cpus[i] );
+        siblings[n] = 0;
+        sysfs_parse_bitmap( name, &siblings[n] );
+        cpu_override.mapping.host_cpu_id[n] = cpus[i];
+        cpu_override.siblings_mask[n] = (ULONG_PTR)1 << n;
+        for (j = 0; j < n; j++)
+        {
+            if (!(siblings[j] & siblings[n])) continue;
+            cpu_override.siblings_mask[j] |= (ULONG_PTR)1 << n;
+            cpu_override.siblings_mask[n] |= (ULONG_PTR)1 << j;
+        }
+        n++;
+    }
+    cpu_override.mapping.cpu_count = n;
+}
+
+#else
+
+static void avoid_unsynced_tsc_cpus(void)
+{
+}
+
+#endif
+
 void fill_cpu_override(void)
 {
     const char *env_override = getenv("WINE_CPU_TOPOLOGY");
@@ -864,7 +1006,10 @@ void fill_cpu_override(void)
     char *s;
 
     if (!env_override)
+    {
+        avoid_unsynced_tsc_cpus();
         return;
+    }
 
 #ifdef _SC_NPROCESSORS_ONLN
     host_cpu_count = sysconf(_SC_NPROCESSORS_ONLN);
@@ -1050,6 +1195,12 @@ error:
     cpu_override.mapping.cpu_count = 0;
     ERR("Invalid WINE_CPU_TOPOLOGY string %s (%s).\n", debugstr_a(env_override), debugstr_a(s));
 }
+#else
+void fill_cpu_override(void)
+{
+    /* do nothing */
+}
+#endif
 
 struct cpu_topology_override *get_cpu_topology_override(void)
 {
@@ -1758,6 +1909,98 @@ static NTSTATUS create_logical_proc_info(void)
     return STATUS_SUCCESS;
 }
 
+#elif defined(__FreeBSD__) || defined(__FreeBSD_kernel__)
+
+/*
+ * this is currently mostly a reduced clone of the macos implementation
+ * it only reports thread counts so that cb2077 don't spawn a single dispatch thread only, and would spawn #threads instead
+ * TODO list:
+ *   smt information
+ *   numa information
+ *   cache information
+ *   package count
+ * it is also tempting to rely on lscpu output, however that would make freebsd wine packaging dependent on lscpu, don't know if that's a good idea
+ * or perhaps go for cpuid directly? however that'd would introduce quite the amount of boiler plates
+ * yet another alternative would be to rely on /compat/linux/sys, however FreeBSD only lists the number of online cores without smt, numa, cache nor package information, and linux compat has to be enabled
+ */
+static NTSTATUS create_logical_proc_info(void)
+{
+    unsigned int pkgs_no, cores_no, lcpu_no, lcpu_per_core, cores_per_package;
+    ULONG_PTR all_cpus_mask = 0;
+    unsigned int i, p, j, k;
+    CACHE_DESCRIPTOR cache[10];
+
+    /* HW_NCPU works in FreeBSD */
+    lcpu_no = peb->NumberOfProcessors;
+
+    /* TODO assume one package */
+    pkgs_no = 1;
+
+    /* TODO assume no SMT */
+    /* physical core number can be fetch with sysctl kern.smp.cores */
+    cores_no = lcpu_no;
+
+    TRACE("%u logical CPUs from %u physical cores across %u packages\n",
+            lcpu_no, cores_no, pkgs_no);
+
+    lcpu_per_core = lcpu_no / cores_no;
+    cores_per_package = cores_no / pkgs_no;
+
+    for(p = 0; p < pkgs_no; ++p)
+    {
+        for(j = 0; j < cores_per_package && p * cores_per_package + j < cores_no; ++j)
+        {
+            ULONG_PTR mask = 0;
+            DWORD phys_core;
+
+            for(k = 0; k < lcpu_per_core; ++k) mask |= (ULONG_PTR)1 << (j * lcpu_per_core + k);
+
+            all_cpus_mask |= mask;
+
+            /* add to package */
+            if(!logical_proc_info_add_by_id( RelationProcessorPackage, p, mask ))
+                return STATUS_NO_MEMORY;
+
+            /* add new core */
+            phys_core = p * cores_per_package + j;
+            if(!logical_proc_info_add_by_id( RelationProcessorCore, phys_core, mask ))
+                return STATUS_NO_MEMORY;
+        }
+    }
+
+    /* TODO cache information */
+    memset(cache, 0, sizeof(cache));
+    cache[1].Level = 1;
+    cache[1].Type = CacheInstruction;
+    cache[1].Associativity = 8; /* reasonable default */
+    cache[1].LineSize = 0x40; /* reasonable default */
+    cache[2].Level = 1;
+    cache[2].Type = CacheData;
+    cache[2].Associativity = 8;
+    cache[2].LineSize = 0x40;
+    cache[3].Level = 2;
+    cache[3].Type = CacheUnified;
+    cache[3].Associativity = 8;
+    cache[3].LineSize = 0x40;
+    cache[4].Level = 3;
+    cache[4].Type = CacheUnified;
+    cache[4].Associativity = 12;
+    cache[4].LineSize = 0x40;
+    for(i = 0; i < 5; i++)
+    {
+        if(!logical_proc_info_add_cache( all_cpus_mask, &cache[i] ))
+            return STATUS_NO_MEMORY;
+    }
+
+    /* TODO numa infomration */
+    if(!logical_proc_info_add_numa_node( all_cpus_mask, 0 ))
+        return STATUS_NO_MEMORY;
+
+    logical_proc_info_add_group( lcpu_no, all_cpus_mask );
+
+    return STATUS_SUCCESS;
+}
+
 #elif defined(HAVE_LIBHWLOC)
 
 static NTSTATUS add_hwloc_cache(hwloc_obj_t obj, int level)
@@ -2989,8 +3232,52 @@ static void get_performance_info( SYSTEM_PERFORMANCE_I
             size_sys = sizeof(val);
             if (!sysctl(mib, 2, &val, &size_sys, NULL, 0) && size_sys == sizeof(val)) totalram = val;
         }
+#if defined(__FreeBSD__) || defined(__FreeBSD_kernel__)
+        /* Available memory as Linux's MemAvailable means it: free plus
+         * inactive pages.  hw.usermem (physical minus wired) counts the
+         * whole page cache as free and reported about twice the real figure
+         * (PLAN 81).  Swap: vm.swap_total and the used blocks of each
+         * device in vm.swap_info (what swapinfo(8) shows). */
         if (!freeram)
         {
+            unsigned int free_pages = 0, inactive_pages = 0;
+            size_t sz = sizeof(free_pages);
+            if (!sysctlbyname( "vm.stats.vm.v_free_count", &free_pages, &sz, NULL, 0 ))
+            {
+                sz = sizeof(inactive_pages);
+                sysctlbyname( "vm.stats.vm.v_inactive_count", &inactive_pages, &sz, NULL, 0 );
+                freeram = ((ULONGLONG)free_pages + inactive_pages) * sysconf( _SC_PAGESIZE );
+            }
+        }
+        if (!totalswap)
+        {
+            unsigned long long swap_total = 0;
+            size_t sz = sizeof(swap_total);
+            if (!sysctlbyname( "vm.swap_total", &swap_total, &sz, NULL, 0 ) && swap_total)
+            {
+                int swmib[16];
+                size_t swmiblen = ARRAY_SIZE(swmib);
+                unsigned long long used = 0;
+
+                totalswap = swap_total;
+                if (!sysctlnametomib( "vm.swap_info", swmib, &swmiblen ) && swmiblen < ARRAY_SIZE(swmib))
+                {
+                    struct xswdev xsw;
+                    int dev;
+                    for (dev = 0; ; dev++)
+                    {
+                        size_t xsz = sizeof(xsw);
+                        swmib[swmiblen] = dev;
+                        if (sysctl( swmib, swmiblen + 1, &xsw, &xsz, NULL, 0 )) break;
+                        used += (unsigned long long)xsw.xsw_used * sysconf( _SC_PAGESIZE );
+                    }
+                }
+                freeswap = used < totalswap ? totalswap - used : 0;
+            }
+        }
+#endif
+        if (!freeram)
+        {
             mib[1] = HW_USERMEM;
             size_sys = sizeof(val);
             if (!sysctl(mib, 2, &val, &size_sys, NULL, 0) && size_sys == sizeof(val)) freeram = val;
@@ -3048,6 +3335,39 @@ static void get_cpu_idle_cycle_times( ULONG64 *times )
 
     fclose( f );
 }
+#elif defined(__FreeBSD__) || defined(__FreeBSD_kernel__)
+
+/* Per-CPU idle time as TSC cycles, as the Linux version computes from
+ * /proc/stat: idle ticks of each CPU (kern.cp_times) x TSC frequency /
+ * stathz (PLAN 81). */
+static void get_cpu_idle_cycle_times( ULONG64 *times )
+{
+    static int clockrate_name[] = { CTL_KERN, KERN_CLOCKRATE };
+    struct clockinfo clockrate;
+    unsigned long long tsc_freq = 0;
+    unsigned int index = 0, host;
+    size_t size = sizeof(clockrate), ncpu;
+    long *cp_times;
+
+    memset( times, 0, peb->NumberOfProcessors * sizeof(*times) );
+    if (sysctl( clockrate_name, 2, &clockrate, &size, NULL, 0 ) || !clockrate.stathz) return;
+    size = sizeof(tsc_freq);
+    if (sysctlbyname( "machdep.tsc_freq", &tsc_freq, &size, NULL, 0 ) || !tsc_freq) return;
+    size = 0;
+    if (sysctlbyname( "kern.cp_times", NULL, &size, NULL, 0 ) || !size) return;
+    if (!(cp_times = malloc( size ))) return;
+    if (!sysctlbyname( "kern.cp_times", cp_times, &size, NULL, 0 ))
+    {
+        ncpu = size / (sizeof(long) * CPUSTATES);
+        for (host = 0; host < ncpu && index < peb->NumberOfProcessors; host++)
+        {
+            if (system_cpu_mask && !(system_cpu_mask & ((ULONG_PTR)1 << host))) continue;
+            times[index++] = (ULONG64)cp_times[host * CPUSTATES + CP_IDLE] * (tsc_freq / clockrate.stathz);
+        }
+    }
+    free( cp_times );
+}
+
 #else
 
 static void get_cpu_idle_cycle_times( ULONG64 *times )
