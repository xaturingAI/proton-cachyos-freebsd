--- dlls/ntdll/unix/virtual.c.orig	2026-10-20 11:07:14 UTC
+++ dlls/ntdll/unix/virtual.c
@@ -6197,63 +6197,56 @@ struct working_set_info_ref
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
