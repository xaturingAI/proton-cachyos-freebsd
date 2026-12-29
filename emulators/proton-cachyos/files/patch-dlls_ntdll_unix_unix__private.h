--- dlls/ntdll/unix/unix_private.h.orig	2026-12-13 22:41:15 UTC
+++ dlls/ntdll/unix/unix_private.h
@@ -118,6 +118,7 @@ struct ntdll_thread_data
     void                     *jmp_buf;       /* setjmp buffer for exception handling */
     BOOL                      system_thread; /* thread runs only on the Unix side */
     int                      *fsync_apc_futex;
+    TEB                      *next_killed;   /* next in the list of killed threads to free */
 };
 
 C_ASSERT( sizeof(struct ntdll_thread_data) <= sizeof(((TEB *)0)->GdiTebBatch) );
@@ -235,7 +236,8 @@ extern NTSTATUS load_builtin( const struct pe_image_in
 extern char *get_alternate_wineloader( WORD machine );
 extern NTSTATUS exec_wineloader( char **argv, int socketfd, const struct pe_image_info *pe_info );
 extern NTSTATUS load_builtin( const struct pe_image_info *image_info, UNICODE_STRING *nt_name,
-                              ANSI_STRING *exp_name, USHORT machine, SECTION_IMAGE_INFORMATION *info,
+                              ANSI_STRING *exp_name, void *version_res, ULONG version_len,
+                              USHORT machine, SECTION_IMAGE_INFORMATION *info,
                               void **module, SIZE_T *size, ULONG_PTR limit_low, ULONG_PTR limit_high, off_t offset );
 extern NTSTATUS load_unixlib_by_name( const UNICODE_STRING *nt_name, void **handle_ret );
 extern BOOL is_builtin_path( const UNICODE_STRING *path, WORD *machine );
@@ -296,11 +298,20 @@ extern NTSTATUS system_time_precise( void *args );
 extern unsigned int alloc_object_attributes( const OBJECT_ATTRIBUTES *attr, struct object_attributes **ret,
                                              data_size_t *ret_len );
 extern NTSTATUS system_time_precise( void *args );
+extern void init_coarse_monotonic_clock(void);
+extern BOOL kernel_clocksource_is_tsc(void);
 
 extern void *steamclient_handle_fault( LPCVOID addr, DWORD err );
 extern void *anon_mmap_fixed( void *start, size_t size, int prot, int flags );
 extern void *anon_mmap_alloc( size_t size, int prot );
 extern void virtual_init(void);
+#ifdef __FreeBSD__
+extern void virtual_set_eac_note_shm( void *fn );
+extern void virtual_set_eac_pread( void *pread_fn, void *mprotect_fn );
+extern void virtual_set_eac_mmap( void *fn );  /* PLAN 74 */
+extern void eac_dump_hooks( const char *when );  /* PLAN 75 diagnostics */
+extern void eac_after_dlopen(void);             /* PLAN 77 */
+#endif
 extern ULONG_PTR get_system_affinity_mask(void);
 extern void virtual_get_system_info( SYSTEM_BASIC_INFORMATION *info, BOOL wow64 );
 extern NTSTATUS virtual_map_builtin_module( HANDLE mapping, void **module, SIZE_T *size,
@@ -590,7 +601,7 @@ extern void set_load_order_app_name( const WCHAR *app_
 };
 
 extern void set_load_order_app_name( const WCHAR *app_name );
-extern enum loadorder get_load_order( const UNICODE_STRING *nt_name );
+extern enum loadorder get_load_order( const UNICODE_STRING *nt_name, void *version_res, ULONG version_len );
 
 static inline WCHAR ntdll_towupper( WCHAR ch )
 {
