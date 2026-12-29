--- dlls/ntdll/unix/virtual.c.orig	2026-12-13 22:41:15 UTC
+++ dlls/ntdll/unix/virtual.c
@@ -101,6 +101,7 @@ WINE_DEFAULT_DEBUG_CHANNEL(virtual);
 #include "wine/debug.h"
 
 WINE_DEFAULT_DEBUG_CHANNEL(virtual);
+WINE_DECLARE_DEBUG_CHANNEL(seh);
 WINE_DECLARE_DEBUG_CHANNEL(module);
 WINE_DECLARE_DEBUG_CHANNEL(virtual_ranges);
 WINE_DECLARE_DEBUG_CHANNEL(virtstat);
@@ -729,7 +730,15 @@ static void *anon_mmap_tryfixed( void *start, size_t s
     ptr = mmap( start, size, prot, MAP_TRYFIXED | MAP_PRIVATE | MAP_ANON | flags, -1, 0 );
 #elif defined(__FreeBSD__) || defined(__FreeBSD_kernel__)
     ptr = mmap( start, size, prot, MAP_FIXED | MAP_EXCL | MAP_PRIVATE | MAP_ANON | flags, -1, 0 );
-    if (ptr == MAP_FAILED && errno == EINVAL) errno = EEXIST;
+    /* FreeBSD reports "range already in use" as EINVAL (old kernels) or ENOMEM
+     * (vm_mmap_to_errno(KERN_NO_SPACE), FreeBSD 15).  Callers such as
+     * try_map_free_area() step to the next slot only on EEXIST, so a busy range
+     * made them give up ("mmap() error Cannot allocate memory").  A range inside
+     * the user address space that fails with ENOMEM is a conflict, not a lack
+     * of memory (anonymous mappings are not limited by RLIMIT_DATA here). */
+    if (ptr == MAP_FAILED && (errno == EINVAL ||
+        (errno == ENOMEM && (char *)start + size <= (char *)0x7ffffffff000 && (char *)start + size > (char *)start)))
+        errno = EEXIST;
 #elif defined(__APPLE__)
     mach_vm_address_t result = (mach_vm_address_t)start;
     kern_return_t ret = mach_vm_map( mach_task_self(), &result, size, 0, VM_FLAGS_FIXED,
@@ -2285,6 +2294,34 @@ static void *alloc_free_area_in_range( struct alloc_ar
     return try_map_free_area_range( area, base, end );
 }
 
+#ifdef _WIN64
+/* The NVIDIA driver reserves 4G + 2M at the first free address from 0x200000000 when a
+ * Vulkan device uses the extensions DLSS needs, and device creation fails if 0x200000000
+ * up to its search limit is taken. Bottom-up allocation would fill exactly that range, so
+ * keep it out of the free areas (but unmapped, the driver looks for it in /proc/self/maps). */
+static char * const blocked_area_start = (char *)0x200000000;
+static char * const blocked_area_end   = (char *)0x300200000;
+#else
+static char * const blocked_area_start = NULL;
+static char * const blocked_area_end   = NULL;
+#endif
+
+static void *alloc_unblocked_area_in_range( struct alloc_area *area, char *base, char *end )
+{
+    char *result;
+
+    if (blocked_area_end <= base || blocked_area_start >= end)
+        return alloc_free_area_in_range( area, base, end );
+
+    if (area->top_down)
+    {
+        if ((result = alloc_free_area_in_range( area, max( base, blocked_area_end ), end ))) return result;
+        return alloc_free_area_in_range( area, base, min( end, blocked_area_start ));
+    }
+    if ((result = alloc_free_area_in_range( area, base, min( end, blocked_area_start )))) return result;
+    return alloc_free_area_in_range( area, max( base, blocked_area_end ), end );
+}
+
 static void *alloc_free_area( char *limit_low, char *limit_high, size_t size, BOOL top_down, int unix_prot, UINT_PTR align_mask )
 {
     struct range_entry *range, *ranges_start, *ranges_end;
@@ -2348,14 +2385,14 @@ static void *alloc_free_area( char *limit_low, char *l
             else
             {
                 /* range is split in two by the preloader reservation, try first part. */
-                if ((result = alloc_free_area_in_range( &area, base, reserve_start )))
+                if ((result = alloc_unblocked_area_in_range( &area, base, reserve_start )))
                     break;
                 /* then fall through to try second part. */
                 base = reserve_end;
             }
         }
 
-        if ((result = alloc_free_area_in_range( &area, base, end )))
+        if ((result = alloc_unblocked_area_in_range( &area, base, end )))
             break;
     }
 
@@ -2545,7 +2582,7 @@ static NTSTATUS map_view( struct file_view **view_ret,
 
             clear_native_views();
             if (!is_win64) increase_try_map_step = FALSE;
-            ptr = alloc_free_area( (void *)limit_low, (void *)limit_high, size, top_down, unix_prot, align_mask );
+            ptr = alloc_free_area( start, end, host_size, top_down, unix_prot, align_mask );
             if (!is_win64) increase_try_map_step = TRUE;
             if (!ptr) return STATUS_NO_MEMORY;
         }
@@ -2557,6 +2594,306 @@ static NTSTATUS map_view( struct file_view **view_ret,
 }
 
 
+#ifdef __FreeBSD__
+/* EAC's Linux module hooks glibc's mmap() to see Windows DLLs being mapped
+ * (PLAN 74): on Linux that is the mmap() Wine itself calls, so EAC sees
+ * eossdk-win64-shipping.dll load and connects its in-game client to EOS.
+ * On FreeBSD Wine calls libc.so.7's mmap(), and EAC's hook sits in the
+ * stand-in's mmap@GLIBC_2.2.5, so EAC never saw the DLL and EOS said
+ * "Anti-cheat client not available".  When the stand-in is loaded,
+ * ntdll's PE file mappings go through its mmap (Linux flags; the ones used
+ * here, MAP_SHARED 1, MAP_PRIVATE 2, MAP_FIXED 0x10, have the same values
+ * on both systems), exactly where Wine's mmap would be hooked on Linux. */
+static void *(*eac_glibc_mmap)( void *, size_t, int, int, int, off_t );
+void virtual_set_eac_mmap( void *fn ) { eac_glibc_mmap = fn; }
+/* the stand-in's eac_note_shm (PLAN 87): wineserver's anonymous mappings
+ * are memfds named "wine-mapping" (server/mapping.c), a name FreeBSD drops;
+ * noted here so readlink /proc/self/fd/N and /proc/self/maps show it */
+static void (*eac_note_shm)( int, const char *, void *, size_t );
+void virtual_set_eac_note_shm( void *fn ) { eac_note_shm = fn; }
+/* the stand-in's pread@GLIBC_2.2.5 / mprotect@GLIBC_2.2.5 (PLAN 90): the
+ * read() fallback for unaligned PE sections goes through them, as it goes
+ * through glibc on Linux, where EAC's in-game hooks can see it */
+static long (*eac_glibc_pread)( int, void *, size_t, off_t );
+static int (*eac_glibc_mprotect)( void *, size_t, int );
+void virtual_set_eac_pread( void *pread_fn, void *mprotect_fn )
+{
+    eac_glibc_pread = pread_fn;
+    eac_glibc_mprotect = mprotect_fn;
+}
+/*
+ * Diagnostics (PLAN 93): does anything (EAC's in-game module) change the EOS
+ * SDK image after Wine loaded it?  EAC hooks only mmap and r_debug_state in
+ * our process, so if it hands its client to EOS by patching the DLL, the
+ * image differs from the file.  Compares every section with the file,
+ * masking what Wine itself changes: base relocations (DIR64 8 bytes,
+ * HIGHLOW 4) and the import address table.  Run on later DLL mappings
+ * (EOS's imports, crypto during EOS start-up, before its anti-cheat check);
+ * logged when the counts change, at most 12 times.  +seh only.
+ */
+static char eos_path[PATH_MAX];
+static char *eos_base;
+static int eos_reports;
+static unsigned long eos_last_total = ~0ul;
+
+static void eos_image_diff( const char *why )
+{
+    unsigned char hdr[4096], *mask = NULL, *file = NULL;
+    unsigned int lfanew, nsec, optsize, imgsize, reloc_rva, reloc_size, iat_rva, iat_size, i, k;
+    unsigned long total = 0;
+    char line[512] = "", report[16][600];
+    int fd, nreport = 0;
+
+    if (!eos_base || eos_reports >= 12) return;
+    {
+        char v;   /* still mapped?  (the DLL could have been unloaded) */
+        if (mincore( eos_base, host_page_size, &v ) == -1) { eos_base = NULL; return; }
+    }
+    if ((fd = open( eos_path, O_RDONLY )) == -1) return;
+    if (pread( fd, hdr, sizeof(hdr), 0 ) != sizeof(hdr)) goto done;
+    lfanew = *(unsigned int *)(hdr + 0x3c);
+    if (lfanew > sizeof(hdr) - 0x200 || memcmp( hdr + lfanew, "PE\0\0", 4 )) goto done;
+    nsec = *(unsigned short *)(hdr + lfanew + 6);
+    optsize = *(unsigned short *)(hdr + lfanew + 20);
+    imgsize = *(unsigned int *)(hdr + lfanew + 24 + 56);
+    reloc_rva = *(unsigned int *)(hdr + lfanew + 24 + 112 + 5 * 8);
+    reloc_size = *(unsigned int *)(hdr + lfanew + 24 + 112 + 5 * 8 + 4);
+    iat_rva = *(unsigned int *)(hdr + lfanew + 24 + 112 + 12 * 8);
+    iat_size = *(unsigned int *)(hdr + lfanew + 24 + 112 + 12 * 8 + 4);
+    if (lfanew + 24 + optsize + nsec * 40 > sizeof(hdr) || imgsize > 0x10000000) goto done;
+    if (!(mask = calloc( 1, imgsize ))) goto done;
+    if (iat_rva && iat_rva + iat_size <= imgsize) memset( mask + iat_rva, 1, iat_size );
+    /* relocations: read the .reloc data from the file (find its section) */
+    for (i = 0; i < nsec && reloc_rva; i++)
+    {
+        unsigned char *sh = hdr + lfanew + 24 + optsize + i * 40;
+        unsigned int va = *(unsigned int *)(sh + 12), raw = *(unsigned int *)(sh + 16), ptr = *(unsigned int *)(sh + 20);
+        unsigned char *rel;
+        unsigned int pos = 0;
+        if (reloc_rva < va || reloc_rva + reloc_size > va + raw) continue;
+        if (!(rel = malloc( reloc_size ))) break;
+        if (pread( fd, rel, reloc_size, ptr + (reloc_rva - va) ) == (ssize_t)reloc_size)
+            while (pos + 8 <= reloc_size)
+            {
+                unsigned int page = *(unsigned int *)(rel + pos), bsize = *(unsigned int *)(rel + pos + 4), e;
+                if (bsize < 8 || pos + bsize > reloc_size) break;
+                for (e = pos + 8; e + 2 <= pos + bsize; e += 2)
+                {
+                    unsigned short ent = *(unsigned short *)(rel + e);
+                    unsigned int rva = page + (ent & 0xfff), n = (ent >> 12) == 10 ? 8 : (ent >> 12) == 3 ? 4 : 0;
+                    if (n && rva + n <= imgsize) memset( mask + rva, 1, n );
+                }
+                pos += bsize;
+            }
+        free( rel );
+        break;
+    }
+    for (i = 0; i < nsec; i++)
+    {
+        unsigned char *sh = hdr + lfanew + 24 + optsize + i * 40;
+        unsigned int vsize = *(unsigned int *)(sh + 8), va = *(unsigned int *)(sh + 12);
+        unsigned int raw = *(unsigned int *)(sh + 16), ptr = *(unsigned int *)(sh + 20);
+        unsigned int n = vsize < raw ? vsize : raw, diffs = 0, shown = 0, len = 0;
+        char name[9] = {0};
+        memcpy( name, sh, 8 );
+        if (!n || va + n > imgsize) continue;
+        {
+            /* every page of the section must still be mapped */
+            size_t pg;
+            char v;
+            for (pg = (va & ~(host_page_size - 1)); pg < va + n; pg += host_page_size)
+                if (mincore( eos_base + pg, host_page_size, &v ) == -1) break;
+            if (pg < va + n) continue;
+        }
+        if (!(file = malloc( n ))) continue;
+        if (pread( fd, file, n, ptr ) == (ssize_t)n)
+        {
+            for (k = 0; k < n; k++)
+            {
+                if (mask[va + k] || (unsigned char)eos_base[va + k] == file[k]) continue;
+                if (shown < 6 && len < sizeof(line) - 40)
+                {
+                    len += snprintf( line + len, sizeof(line) - len, " +%#x %02x->%02x", va + k, file[k], (unsigned char)eos_base[va + k] );
+                    shown++;
+                }
+                diffs++;
+            }
+        }
+        free( file );
+        file = NULL;
+        total += diffs;
+        if (diffs && nreport < 16)
+            snprintf( report[nreport++], sizeof(report[0]), "%-8s %u of %u bytes differ from the file (%s):%s",
+                      name, diffs, n, why, line );
+        line[0] = 0;
+    }
+    if (total != eos_last_total)    /* only when something changed since the last report */
+    {
+        for (i = 0; i < (unsigned int)nreport; i++) TRACE_(seh)( "eos image: %s\n", report[i] );
+        TRACE_(seh)( "eos image: %lu bytes differ in all, relocations and IAT masked (%s)\n", total, why );
+        eos_last_total = total;
+        eos_reports++;
+    }
+done:
+    free( mask );
+    close( fd );
+}
+
+
+/*
+ * Diagnostics (PLAN 102): EOS finds EAC's in-game client by calling its
+ * KERNEL32 GetProcAddress import with the magic module 0xE08 (PLAN 100).
+ * Only a hook can answer that, and the likeliest hook is EAC rewriting
+ * that one import slot.  eos_image_diff masks the import table, so this
+ * watches the slot by itself: the first value and every change, with the
+ * DLL mapping that triggered the check.  A change that later goes back
+ * to kernel32 means EAC patched it and Wine's import snapping undid it;
+ * no change at all means EAC never tried.  Reads the import directory
+ * from the file, the slot from memory.  +seh only, at most 16 lines.
+ */
+static unsigned int eos_gpa_rva;          /* RVA of the GetProcAddress slot, 0 = not found yet */
+static int eos_gpa_state;                 /* 0 = not looked, 1 = found, 2 = not in the file */
+static ULONG_PTR eos_gpa_last;
+static int eos_gpa_lines;
+
+/* file offset of an RVA, from the section table in hdr; 0 if outside */
+static unsigned int eos_rva_to_off( const unsigned char *hdr, unsigned int lfanew, unsigned int rva )
+{
+    unsigned int nsec = *(const unsigned short *)(hdr + lfanew + 6);
+    unsigned int optsize = *(const unsigned short *)(hdr + lfanew + 20), i;
+    for (i = 0; i < nsec; i++)
+    {
+        const unsigned char *sh = hdr + lfanew + 24 + optsize + i * 40;
+        unsigned int va = *(const unsigned int *)(sh + 12), raw = *(const unsigned int *)(sh + 16);
+        unsigned int ptr = *(const unsigned int *)(sh + 20);
+        if (rva >= va && rva < va + raw) return ptr + (rva - va);
+    }
+    return 0;
+}
+
+static void eos_find_gpa_slot(void)
+{
+    unsigned char hdr[4096], desc[20];
+    unsigned int lfanew, imp_rva, off, d;
+    int fd;
+
+    eos_gpa_state = 2;
+    if ((fd = open( eos_path, O_RDONLY )) == -1) return;
+    if (pread( fd, hdr, sizeof(hdr), 0 ) != sizeof(hdr)) goto done;
+    lfanew = *(unsigned int *)(hdr + 0x3c);
+    if (lfanew > sizeof(hdr) - 0x200 || memcmp( hdr + lfanew, "PE\0\0", 4 )) goto done;
+    if (lfanew + 24 + *(unsigned short *)(hdr + lfanew + 20) + *(unsigned short *)(hdr + lfanew + 6) * 40 > sizeof(hdr))
+        goto done;
+    imp_rva = *(unsigned int *)(hdr + lfanew + 24 + 112 + 1 * 8);   /* import directory */
+    if (!imp_rva || !(off = eos_rva_to_off( hdr, lfanew, imp_rva ))) goto done;
+    for (d = 0; d < 256; d++)                                       /* IMAGE_IMPORT_DESCRIPTORs */
+    {
+        char name[32] = "";
+        unsigned int oft, ft, noff, toff, k;
+        if (pread( fd, desc, 20, off + d * 20 ) != 20) break;
+        oft = *(unsigned int *)desc;
+        ft = *(unsigned int *)(desc + 16);
+        if (!*(unsigned int *)(desc + 12)) break;                   /* Name == 0: end */
+        if (!(noff = eos_rva_to_off( hdr, lfanew, *(unsigned int *)(desc + 12) ))) continue;
+        if (pread( fd, name, sizeof(name) - 1, noff ) <= 0 || strcasecmp( name, "KERNEL32.dll" )) continue;
+        if (!(toff = eos_rva_to_off( hdr, lfanew, oft ? oft : ft ))) continue;
+        for (k = 0; k < 4096; k++)                                  /* 64-bit thunks */
+        {
+            ULONG64 t;
+            char fn[16] = "";
+            unsigned int fnoff;
+            if (pread( fd, &t, 8, toff + k * 8 ) != 8 || !t) break;
+            if (t >> 63) continue;                                  /* by ordinal */
+            if (!(fnoff = eos_rva_to_off( hdr, lfanew, (unsigned int)t + 2 ))) continue;
+            if (pread( fd, fn, 15, fnoff ) > 0 && !strcmp( fn, "GetProcAddress" ))
+            {
+                eos_gpa_rva = ft + k * 8;
+                eos_gpa_state = 1;
+                TRACE_(seh)( "eos iat: KERNEL32 GetProcAddress slot at RVA %#x\n", eos_gpa_rva );
+                goto done;
+            }
+        }
+    }
+    TRACE_(seh)( "eos iat: no KERNEL32 GetProcAddress import found\n" );
+done:
+    close( fd );
+}
+
+static void eos_iat_watch( const char *why )
+{
+    ULONG_PTR v;
+    char c;
+
+    if (!eos_base || eos_gpa_lines >= 16) return;
+    if (!eos_gpa_state) eos_find_gpa_slot();
+    if (eos_gpa_state != 1) return;
+    /* the page must still be mapped (the DLL could have been unloaded) */
+    if (mincore( ROUND_ADDR( eos_base + eos_gpa_rva, host_page_mask ), host_page_size, &c ) == -1) return;
+    v = *(volatile ULONG_PTR *)(eos_base + eos_gpa_rva);
+    if (eos_gpa_lines && v == eos_gpa_last) return;
+    TRACE_(seh)( "eos iat: GetProcAddress slot %p = %#lx%s (%s)\n", eos_base + eos_gpa_rva, (unsigned long)v,
+                 !eos_gpa_lines ? " first" : " CHANGED", why );
+    eos_gpa_last = v;
+    eos_gpa_lines++;
+}
+
+static void *pe_file_mmap( void *addr, size_t len, int prot, int flags, int fd, off_t off )
+{
+    if (eac_glibc_mmap && TRACE_ON(seh))
+    {
+        /* diagnostics (PLAN 75): note the Epic DLL's mapping and EAC's hooks then */
+        struct kinfo_file kf;
+        kf.kf_structsize = sizeof(kf);
+        if (fcntl( fd, F_KINFO, &kf ) == 0 && strcasestr( kf.kf_path, "eossdk-win64-shipping.dll" ))
+        {
+            static int dumped;
+            TRACE_(seh)( "eac hooks: mapping %s at %p (+%#lx, %#zx bytes) through the stand-in's mmap\n",
+                         kf.kf_path, addr, (long)off, len );
+            if (!dumped++) eac_dump_hooks( "when eossdk-win64-shipping.dll is mapped" );
+            if (!off && !eos_base)                 /* the header: the image base */
+            {
+                eos_base = addr;
+                snprintf( eos_path, sizeof(eos_path), "%s", kf.kf_path );
+            }
+        }
+        else if (eos_base && fcntl( fd, F_KINFO, &kf ) == 0 && kf.kf_type == KF_TYPE_VNODE)
+        {
+            const char *slash = strrchr( kf.kf_path, '/' );
+            eos_image_diff( slash ? slash + 1 : kf.kf_path );
+            eos_iat_watch( slash ? slash + 1 : kf.kf_path );
+            {
+                /* PLAN 105: does EAC hook more once EOS is loaded?  Its hooks
+                 * again at the 1st, 10th, 40th and 150th DLL mapped after EOS. */
+                static int later;
+                char when[300];
+                later++;
+                if (later == 1 || later == 10 || later == 40 || later == 150)
+                {
+                    snprintf( when, sizeof(when), "DLL #%d after eossdk (%s)", later, slash ? slash + 1 : kf.kf_path );
+                    eac_dump_hooks( when );
+                }
+            }
+        }
+    }
+    if (eac_note_shm)
+    {
+        struct kinfo_file kf;
+        kf.kf_structsize = sizeof(kf);
+        if (fcntl( fd, F_KINFO, &kf ) == 0 && kf.kf_type == KF_TYPE_SHM && !kf.kf_path[0])
+        {
+            void *r = eac_glibc_mmap ? eac_glibc_mmap( addr, len, prot, flags, fd, off )
+                                     : mmap( addr, len, prot, flags, fd, off );
+            if (r != MAP_FAILED) eac_note_shm( fd, "wine-mapping", r, len );
+            return r;
+        }
+    }
+    if (eac_glibc_mmap) return eac_glibc_mmap( addr, len, prot, flags, fd, off );
+    return mmap( addr, len, prot, flags, fd, off );
+}
+#else
+#define pe_file_mmap mmap
+#endif
+
 /***********************************************************************
  *           map_file_into_view
  *
@@ -2580,7 +2917,12 @@ static NTSTATUS map_file_into_view( struct file_view *
     {
         /* changes to the file are not guaranteed to be visible in read-only MAP_PRIVATE mappings,
          * but they are on Linux so we take advantage of it */
-#ifdef __linux__
+#if defined(__linux__) || defined(__FreeBSD__)
+        /* FreeBSD too: a private file mapping shows the file's pages until
+         * it is written (copy on write), as on Linux.  Same flags as Linux
+         * also mean EAC's in-game mmap hook and /proc/self/maps see the
+         * DLL sections as Linux Wine maps them (private, not shared;
+         * PLAN 87) */
         flags |= MAP_PRIVATE;
 #else
         flags |= MAP_SHARED;
@@ -2599,7 +2941,7 @@ static NTSTATUS map_file_into_view( struct file_view *
        and if alignment is correct */
     if ((!removable || (flags & MAP_SHARED)) && host_addr == map_addr && host_size == map_size)
     {
-        if (mmap( host_addr, host_size, prot, flags, fd, offset ) != MAP_FAILED)
+        if (pe_file_mmap( host_addr, host_size, prot, flags, fd, offset ) != MAP_FAILED)
             return STATUS_SUCCESS;
 
         switch (errno)
@@ -2631,6 +2973,14 @@ static NTSTATUS map_file_into_view( struct file_view *
         return STATUS_INVALID_PARAMETER;
     }
 
+#ifdef __FreeBSD__
+    if (eac_glibc_mprotect && eac_glibc_pread)
+    {
+        eac_glibc_mprotect( map_addr, map_size, PROT_READ | PROT_WRITE );
+        eac_glibc_pread( fd, map_addr, size, offset );
+        return STATUS_SUCCESS;
+    }
+#endif
     mprotect( map_addr, map_size, PROT_READ | PROT_WRITE );
     pread( fd, map_addr, size, offset );
     return STATUS_SUCCESS;
@@ -2952,7 +3302,7 @@ static NTSTATUS map_pe_header( void *ptr, size_t size,
 
     if (!*removable && map_size)
     {
-        if (mmap( ptr, map_size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE, fd, 0 ) != MAP_FAILED)
+        if (pe_file_mmap( ptr, map_size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE, fd, 0 ) != MAP_FAILED)
         {
             if (size > map_size) pread( fd, (char *)ptr + map_size, size - map_size, map_size );
             return STATUS_SUCCESS;
@@ -3503,11 +3853,11 @@ static unsigned int get_mapping_info( HANDLE handle, A
  */
 static unsigned int get_mapping_info( HANDLE handle, ACCESS_MASK access, unsigned int *sec_flags,
                                       mem_size_t *full_size, HANDLE *shared_file,
-                                      struct pe_image_info **info, UNICODE_STRING *nt_name,
-                                      ANSI_STRING *exp_name )
+                                      struct pe_image_info **info, void **version_res,
+                                      ULONG *version_len, UNICODE_STRING *nt_name, ANSI_STRING *exp_name )
 {
     struct pe_image_info *image_info;
-    SIZE_T namelen, total, size = 1024;
+    SIZE_T namelen, total, size = 2048;
     unsigned int status;
 
     for (;;)
@@ -3523,6 +3873,7 @@ static unsigned int get_mapping_info( HANDLE handle, A
             *sec_flags   = reply->flags;
             *full_size   = reply->size;
             namelen      = reply->name_len;
+            *version_len = reply->ver_len;
             total        = reply->total;
             *shared_file = wine_server_ptr_handle( reply->shared_file );
         }
@@ -3538,10 +3889,12 @@ static unsigned int get_mapping_info( HANDLE handle, A
     {
         assert( total >= sizeof(*image_info) );
         total -= sizeof(*image_info);
-        nt_name->Buffer = (WCHAR *)(image_info + 1);
+        assert( total >= *version_len + namelen );
+        *version_res = image_info + 1;
+        nt_name->Buffer = (WCHAR *)((char *)(image_info + 1) + *version_len);
         nt_name->Length = nt_name->MaximumLength = namelen;
         exp_name->Buffer = (char *)nt_name->Buffer + namelen;
-        exp_name->Length = exp_name->MaximumLength = total - namelen;
+        exp_name->Length = exp_name->MaximumLength = total - *version_len - namelen;
         *info = image_info;
     }
     else free( image_info );
@@ -3620,6 +3973,7 @@ static NTSTATUS virtual_map_image( HANDLE mapping, voi
                                    USHORT machine, struct pe_image_info *image_info,
                                    UNICODE_STRING *nt_name, BOOL is_builtin, off_t offset)
 {
+    const char *disable_exe_aslr = getenv( "WINE_DISABLE_EXE_ASLR" );
     int unix_fd = -1, needs_close;
     int shared_fd = -1, shared_needs_close = 0;
     SIZE_T size = image_info->map_size;
@@ -3641,7 +3995,8 @@ static NTSTATUS virtual_map_image( HANDLE mapping, voi
     }
 
     if (!image_info->map_addr &&
-        (image_info->image_charact & IMAGE_FILE_DLL) &&
+        ((image_info->image_charact & IMAGE_FILE_DLL) || !disable_exe_aslr ||
+         strcmp( disable_exe_aslr, "1" )) &&
         (image_info->image_flags & IMAGE_FLAGS_ImageDynamicallyRelocated))
     {
         SERVER_START_REQ( get_image_map_address )
@@ -3711,6 +4066,8 @@ static unsigned int virtual_map_section( HANDLE handle
     ACCESS_MASK access;
     SIZE_T size;
     struct pe_image_info *image_info = NULL;
+    void *version_res;
+    ULONG version_len;
     UNICODE_STRING nt_name;
     ANSI_STRING exp_name;
     void *base;
@@ -3744,7 +4101,7 @@ static unsigned int virtual_map_section( HANDLE handle
     }
 
     res = get_mapping_info( handle, access, &sec_flags, &full_size, &shared_file,
-                            &image_info, &nt_name, &exp_name );
+                            &image_info, &version_res, &version_len, &nt_name, &exp_name );
     if (res) return res;
 
     offset.QuadPart = offset_ptr ? offset_ptr->QuadPart : 0;
@@ -3760,7 +4117,7 @@ static unsigned int virtual_map_section( HANDLE handle
             NtCurrentTeb64()->Tib.ArbitraryUserPointer = PtrToUlong(NtCurrentTeb()->Tib.ArbitraryUserPointer);
         }
         /* check if we can replace that mapping with the builtin */
-        res = load_builtin( image_info, &nt_name, &exp_name, machine, &info,
+        res = load_builtin( image_info, &nt_name, &exp_name, version_res, version_len, machine, &info,
                             addr_ptr, size_ptr, limit_low, limit_high, offset.QuadPart );
         if (res == STATUS_IMAGE_ALREADY_LOADED)
             res = virtual_map_image( handle, addr_ptr, size_ptr, shared_file, limit_low, limit_high,
@@ -4019,12 +4376,14 @@ NTSTATUS virtual_map_builtin_module( HANDLE mapping, v
     unsigned int sec_flags;
     HANDLE shared_file;
     struct pe_image_info *image_info = NULL;
+    void *version_res;
+    ULONG version_len;
     NTSTATUS status;
     UNICODE_STRING nt_name;
     ANSI_STRING exp_name;
 
     if ((status = get_mapping_info( mapping, SECTION_MAP_READ, &sec_flags, &full_size, &shared_file,
-                                    &image_info, &nt_name, &exp_name )))
+                                    &image_info, &version_res, &version_len, &nt_name, &exp_name )))
         return status;
 
     if (!image_info) return STATUS_INVALID_PARAMETER;
@@ -4067,11 +4426,13 @@ NTSTATUS virtual_map_module( HANDLE mapping, void **mo
     unsigned int sec_flags;
     HANDLE shared_file;
     struct pe_image_info *image_info = NULL;
+    void *version_res;
+    ULONG version_len;
     UNICODE_STRING nt_name;
     ANSI_STRING exp_name;
 
     if ((status = get_mapping_info( mapping, SECTION_MAP_READ, &sec_flags, &full_size, &shared_file,
-                                    &image_info, &nt_name, &exp_name )))
+                                    &image_info, &version_res, &version_len, &nt_name, &exp_name )))
         return status;
 
     if (!image_info) return STATUS_INVALID_PARAMETER;
@@ -4080,7 +4441,7 @@ NTSTATUS virtual_map_module( HANDLE mapping, void **mo
     *size = 0;
 
     /* check if we can replace that mapping with the builtin */
-    status = load_builtin( image_info, &nt_name, &exp_name, machine, info,
+    status = load_builtin( image_info, &nt_name, &exp_name, version_res, version_len, machine, info,
                            module, size, limit_low, limit_high, 0 );
     if (status == STATUS_IMAGE_ALREADY_LOADED)
     {
@@ -6194,63 +6555,56 @@ struct working_set_info_ref
     SIZE_T orig_index;
 };
 
-#if defined(HAVE_LIBPROCSTAT)
+#if defined(__FreeBSD__) || defined(__DragonFly__)
+/* No /proc/self/pagemap here. The old libprocstat vmmap approach reported
+ * every anonymous page as invalid, because FreeBSD >= 13 reports anonymous
+ * memory as KVME_TYPE_SWAP. Use mincore(2) to get real per-page residency,
+ * which matches the Linux pagemap "present" bit. */
 struct fill_working_set_info_data
 {
-    struct procstat *pstat;
-    struct kinfo_proc *kip;
-    unsigned int vmentry_count;
-    struct kinfo_vmentry *vmentries;
+    char vec[256];
+    SIZE_T buffer_start;
+    SIZE_T buffer_len;
+    SIZE_T end_page;
 };
 
 static void init_fill_working_set_info_data( struct fill_working_set_info_data *d, char *end )
 {
-    unsigned int proc_count;
-
-    d->kip = NULL;
-    d->vmentry_count = 0;
-    d->vmentries = NULL;
-
-    if ((d->pstat = procstat_open_sysctl()))
-        d->kip = procstat_getprocs( d->pstat, KERN_PROC_PID, getpid(), &proc_count );
-    if (d->kip)
-        d->vmentries = procstat_getvmmap( d->pstat, d->kip, &d->vmentry_count );
-    if (!d->vmentries)
-        WARN( "couldn't get process vmmap, errno %d\n", errno );
+    d->buffer_start = 0;
+    d->buffer_len = 0;
+    d->end_page = (UINT_PTR)end / host_page_size;
 }
 
 static void free_fill_working_set_info_data( struct fill_working_set_info_data *d )
 {
-    if (d->vmentries)
-        procstat_freevmmap( d->pstat, d->vmentries );
-    if (d->kip)
-        procstat_freeprocs( d->pstat, d->kip );
-    if (d->pstat)
-        procstat_close( d->pstat );
 }
 
 static void fill_working_set_info( struct fill_working_set_info_data *d, struct file_view *view, BYTE vprot,
                                    struct working_set_info_ref *ref, SIZE_T count,
                                    MEMORY_WORKING_SET_EX_INFORMATION *info )
 {
-    SIZE_T i;
-    int j;
+    SIZE_T i, page, view_end_page = ((UINT_PTR)view->base + view->size) / host_page_size;
+    MEMORY_WORKING_SET_EX_INFORMATION *p;
+    BOOL resident;
 
     for (i = 0; i < count; ++i)
     {
-        MEMORY_WORKING_SET_EX_INFORMATION *p = &info[ref[i].orig_index];
-        struct kinfo_vmentry *entry = NULL;
+        page = (UINT_PTR)ref[i].addr / host_page_size;
+        p = &info[ref[i].orig_index];
 
-        for (j = 0; j < d->vmentry_count; j++)
+        if (page < d->buffer_start || page >= d->buffer_start + d->buffer_len)
         {
-            if (d->vmentries[j].kve_start <= (ULONG_PTR)p->VirtualAddress && (ULONG_PTR)p->VirtualAddress <= d->vmentries[j].kve_end)
-            {
-                entry = &d->vmentries[j];
-                break;
-            }
+            /* stay inside the view: the whole range is then mapped */
+            SIZE_T n = min( sizeof(d->vec), view_end_page - page );
+
+            d->buffer_start = page;
+            d->buffer_len = n;
+            if (mincore( (void *)(page * host_page_size), n * host_page_size, d->vec ))
+                memset( d->vec, 0, n );
         }
+        resident = (d->vec[page - d->buffer_start] & MINCORE_INCORE) != 0;
 
-        p->VirtualAttributes.Valid = !(vprot & VPROT_GUARD) && (vprot & 0x0f) && entry && entry->kve_type != KVME_TYPE_SWAP;
+        p->VirtualAttributes.Valid = !(vprot & VPROT_GUARD) && (vprot & 0x0f) && resident;
         p->VirtualAttributes.Shared = !is_view_valloc( view );
         if (p->VirtualAttributes.Shared && p->VirtualAttributes.Valid)
             p->VirtualAttributes.ShareCount = 1; /* FIXME */
