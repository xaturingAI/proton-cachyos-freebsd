--- dlls/ntdll/loader.c.orig	2026-12-13 22:41:15 UTC
+++ dlls/ntdll/loader.c
@@ -44,6 +44,7 @@ WINE_DECLARE_DEBUG_CHANNEL(winediag);
 WINE_DECLARE_DEBUG_CHANNEL(loaddll);
 WINE_DECLARE_DEBUG_CHANNEL(imports);
 WINE_DECLARE_DEBUG_CHANNEL(winediag);
+WINE_DECLARE_DEBUG_CHANNEL(eos);
 
 #ifdef _WIN64
 #define DEFAULT_SECURITY_COOKIE_64  (((ULONGLONG)0x00002b99 << 32) | 0x2ddfa232)
@@ -147,6 +148,7 @@ typedef struct _wine_modref
     struct file_id        id;
     ULONG                 CheckSum;
     BOOL                  system;
+    void                 *ai_limit_compute_thunk;
 } WINE_MODREF;
 
 static UINT tls_module_count = 32;     /* number of modules with TLS directory */
@@ -1764,6 +1766,211 @@ static void call_tls_callbacks( HMODULE module, UINT r
     }
 }
 
+#if defined(__x86_64__) && !defined(__arm64ec__)
+typedef BYTE *(WINAPI *unity_get_gfx_device_func)(void);
+typedef void *(WINAPI *unity_select_compute_variant_func)(BYTE *shader);
+
+static void *WINAPI ai_limit_select_compute_variant( BYTE *shader, unity_get_gfx_device_func get_device,
+                                                     unity_select_compute_variant_func select_variant )
+{
+    BYTE *device = get_device(), *variants, *dx11 = NULL;
+    SIZE_T count, i;
+
+    if (!device || *(UINT *)(device + 0x1e84) != 18) return select_variant( shader );
+
+    variants = *(BYTE **)(shader + 0x38);
+    count = *(SIZE_T *)(shader + 0x48);
+    for (i = 0; i < count; ++i)
+    {
+        BYTE *variant = variants + i * 0x50;
+
+        /* Never replace a native DX12 entry, even if its kernel list is empty. */
+        if (*(UINT *)variant == 18) return select_variant( shader );
+        if (*(UINT *)variant == 2 && !*(UINT *)(variant + 4) && *(SIZE_T *)(variant + 0x18))
+            dx11 = variant;
+    }
+
+    /* The inspected DX11 entries contain DXBC cs_5_0 programs usable by DX12.
+     * Return the owned entry without copying its vectors or changing the device. */
+    return dx11 ? dx11 : select_variant( shader );
+}
+
+#include "pshpack1.h"
+struct ai_limit_compute_thunk
+{
+    BYTE mov_rdx[2];
+    unity_get_gfx_device_func get_device;
+    BYTE mov_r8[2];
+    unity_select_compute_variant_func select_variant;
+    BYTE jump[6];
+    void *hook;
+    BYTE original[20];
+    BYTE return_jump[6];
+    void *return_address;
+};
+#include "poppack.h"
+
+C_ASSERT(offsetof(struct ai_limit_compute_thunk, original) == 34);
+C_ASSERT(sizeof(struct ai_limit_compute_thunk) == 68);
+
+static void patch_ai_limit_compute_shaders( WINE_MODREF *wm )
+{
+    static const BYTE jump[] = {0xff, 0x25, 0, 0, 0, 0};
+    struct ai_limit_compute_thunk *thunk;
+    BYTE *base = wm->ldr.DllBase, *target = base + 0x6049a0;
+    const WCHAR *app, *p;
+    void *allocation = NULL, *address;
+    SIZE_T size;
+    ULONG old_protect, unused;
+    NTSTATUS status;
+
+    if (wm->ai_limit_compute_thunk || (wm->ldr.Flags & LDR_WINE_INTERNAL) ||
+        wcsicmp( wm->ldr.BaseDllName.Buffer, L"UnityPlayer.dll" )) return;
+    app = NtCurrentTeb()->Peb->ProcessParameters->ImagePathName.Buffer;
+    if ((p = wcsrchr( app, '\\' ))) app = p + 1;
+    if ((p = wcsrchr( app, '/' ))) app = p + 1;
+    if (wcsicmp( app, L"AI-LIMIT.exe" )) return;
+
+    /* AI LIMIT's Unity 2022.3.39f1. Check the complete selector and device
+     * getter before relying on their private layout or relocating the prologue.
+     * These code ranges have no base relocations. Unknown builds stay untouched. */
+    if (wm->ldr.TimeDateStamp != 0x6696cce1 || wm->ldr.SizeOfImage != 0x1e57000 ||
+        RtlImageNtHeader( wm->ldr.DllBase )->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
+        RtlComputeCrc32( 0, target, 0x259 ) != 0xcf04ef1f ||
+        RtlComputeCrc32( 0, base + 0x705e80, 0xe5 ) != 0xeb25b6f4)
+    {
+        WARN_(loaddll)("AI LIMIT: skipping DX12 compute fallback for an unrecognized UnityPlayer.dll.\n");
+        return;
+    }
+
+    size = sizeof(*thunk);
+    status = NtAllocateVirtualMemory( NtCurrentProcess(), &allocation, 0, &size,
+                                      MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE );
+    if (status) goto failed;
+    thunk = allocation;
+    thunk->mov_rdx[0] = 0x48;
+    thunk->mov_rdx[1] = 0xba;
+    thunk->get_device = (unity_get_gfx_device_func)(base + 0x705e80);
+    thunk->mov_r8[0] = 0x49;
+    thunk->mov_r8[1] = 0xb8;
+    thunk->select_variant = (unity_select_compute_variant_func)thunk->original;
+    memcpy( thunk->jump, jump, sizeof(jump) );
+    thunk->hook = ai_limit_select_compute_variant;
+    /* Four complete MOVs save nonvolatile registers in the caller's home area.
+     * They are position independent and leave RSP unchanged. The rest of Unity's
+     * prologue and its original unwind information remain at their original RVAs. */
+    memcpy( thunk->original, target, sizeof(thunk->original) );
+    memcpy( thunk->return_jump, jump, sizeof(jump) );
+    thunk->return_address = target + sizeof(thunk->original);
+
+    address = allocation;
+    size = sizeof(*thunk);
+    status = NtProtectVirtualMemory( NtCurrentProcess(), &address, &size, PAGE_EXECUTE_READ, &unused );
+    if (status) goto failed;
+    status = NtFlushInstructionCache( NtCurrentProcess(), allocation, sizeof(*thunk) );
+    if (status) goto failed;
+
+    address = target;
+    size = sizeof(jump) + sizeof(allocation);
+    status = NtProtectVirtualMemory( NtCurrentProcess(), &address, &size, PAGE_EXECUTE_READWRITE, &old_protect );
+    if (status) goto failed;
+    /* Install under the loader lock, before this module's TLS callbacks/DllMain. */
+    memcpy( target, jump, sizeof(jump) );
+    memcpy( target + sizeof(jump), &allocation, sizeof(allocation) );
+    status = NtFlushInstructionCache( NtCurrentProcess(), target, sizeof(thunk->original) );
+    if (!status)
+        status = NtProtectVirtualMemory( NtCurrentProcess(), &address, &size, old_protect, &unused );
+    if (status)
+    {
+        memcpy( target, thunk->original, sizeof(thunk->original) );
+        NtFlushInstructionCache( NtCurrentProcess(), target, sizeof(thunk->original) );
+        NtProtectVirtualMemory( NtCurrentProcess(), &address, &size, old_protect, &unused );
+        goto failed;
+    }
+    wm->ai_limit_compute_thunk = allocation;
+    TRACE_(loaddll)("AI LIMIT: enabled DX12 compute-shader fallback for Unity 2022.3.39f1.\n");
+    return;
+
+failed:
+    if (allocation)
+    {
+        size = 0;
+        NtFreeVirtualMemory( NtCurrentProcess(), &allocation, &size, MEM_RELEASE );
+    }
+    WARN_(loaddll)("AI LIMIT: could not install DX12 compute-shader fallback, status %#lx.\n", status);
+}
+#else
+static void patch_ai_limit_compute_shaders( WINE_MODREF *wm ) {}
+#endif
+
+#ifdef __i386__
+static void patch_max_payne_cpu_detection( WINE_MODREF *wm )
+{
+    static const BYTE expected[] =
+    {
+        0x66, 0x60, 0xb8, 0x00, 0x00, 0x00, 0x00, 0x0f, 0xa2,
+        0x89, 0x45, 0xdc, 0x88, 0x5d, 0xc0, 0x88, 0x7d, 0xc1,
+        0xc1, 0xeb, 0x10, 0x88, 0x5d, 0xc2, 0x88, 0x7d, 0xc3,
+        0x88, 0x55, 0xc4, 0x88, 0x75, 0xc5, 0xc1, 0xea, 0x10,
+        0x88, 0x55, 0xc6, 0x88, 0x75, 0xc7, 0x88, 0x4d, 0xc8,
+        0x88, 0x6d, 0xc9, 0xc1, 0xe9, 0x10, 0x88, 0x4d, 0xca,
+        0x88, 0x6d, 0xcb, 0xc6, 0x45, 0xcc, 0x00, 0x85, 0xc0,
+        0x66, 0x61, 0x8b, 0x45, 0xdc, 0x83, 0xe0, 0x0f,
+        0x89, 0x45, 0xdc, 0x0f, 0x84, 0x92, 0x12, 0x00, 0x00,
+        0x83, 0xf8, 0x01, 0x72, 0x38, 0x66, 0x60,
+    };
+    static const BYTE replacement[] = {0x85, 0xc0, 0x90}; /* test eax,eax; nop */
+    BYTE *base = wm->ldr.DllBase, *target;
+    const WCHAR *app, *p;
+    void *address;
+    SIZE_T size;
+    ULONG old_protect, unused;
+    NTSTATUS status;
+
+    if ((wm->ldr.Flags & LDR_WINE_INTERNAL) || wcsicmp( wm->ldr.BaseDllName.Buffer, L"rlmfc.dll" )) return;
+    app = NtCurrentTeb()->Peb->ProcessParameters->ImagePathName.Buffer;
+    if ((p = wcsrchr( app, '\\' ))) app = p + 1;
+    if ((p = wcsrchr( app, '/' ))) app = p + 1;
+    if (wcsicmp( app, L"maxpayne.exe" )) return;
+
+    /* LuigoAlma identified the erroneous CPUID(0).EAX & 0xf test in rlmfc.
+     * Keep the full leaf count so 0x10 does not select the broken scalar path.
+     * Verify the relocation-free instruction sequence before changing it. */
+    if (wm->ldr.TimeDateStamp != 0x3c03ab3e || wm->ldr.SizeOfImage != 0x67000 ||
+        RtlImageNtHeader( wm->ldr.DllBase )->FileHeader.Machine != IMAGE_FILE_MACHINE_I386 ||
+        memcmp( base + 0x256a9, expected, sizeof(expected) ))
+    {
+        TRACE_(loaddll)("Max Payne: skipping CPU detection fix for an unrecognized rlmfc.dll.\n");
+        return;
+    }
+
+    target = base + 0x256ed;
+    address = target;
+    size = sizeof(replacement);
+    status = NtProtectVirtualMemory( NtCurrentProcess(), &address, &size, PAGE_EXECUTE_READWRITE, &old_protect );
+    if (status) goto failed;
+    /* Called under the loader lock, before rlmfc's TLS callbacks or DllMain. */
+    memcpy( target, replacement, sizeof(replacement) );
+    status = NtFlushInstructionCache( NtCurrentProcess(), target, sizeof(replacement) );
+    if (!status)
+        status = NtProtectVirtualMemory( NtCurrentProcess(), &address, &size, old_protect, &unused );
+    if (status)
+    {
+        memcpy( target, expected + 0x256ed - 0x256a9, sizeof(replacement) );
+        NtFlushInstructionCache( NtCurrentProcess(), target, sizeof(replacement) );
+        NtProtectVirtualMemory( NtCurrentProcess(), &address, &size, old_protect, &unused );
+        goto failed;
+    }
+    TRACE_(loaddll)("Max Payne: fixed rlmfc.dll CPU detection for JPEG loading.\n");
+    return;
+
+failed:
+    WARN_(loaddll)("Max Payne: could not fix rlmfc.dll CPU detection, status %#lx.\n", status);
+}
+#else
+static void patch_max_payne_cpu_detection( WINE_MODREF *wm ) {}
+#endif
+
 /*************************************************************************
  *              MODULE_InitDLL
  */
@@ -1778,6 +1985,8 @@ static NTSTATUS MODULE_InitDLL( WINE_MODREF *wm, UINT 
     /* Skip calls for modules loaded with special load flags */
 
     if (wm->ldr.Flags & (LDR_DONT_RESOLVE_REFS | LDR_DONT_CALL_DLLMAIN)) return STATUS_SUCCESS;
+    if (reason == DLL_PROCESS_ATTACH) patch_ai_limit_compute_shaders( wm );
+    if (reason == DLL_PROCESS_ATTACH) patch_max_payne_cpu_detection( wm );
     if (wm->ldr.TlsIndex == -1) call_tls_callbacks( wm->ldr.DllBase, reason );
     if (!entry) return STATUS_SUCCESS;
 
@@ -2240,6 +2449,129 @@ static BOOL is_hidden_export( void *proc )
 }
 
 
+/* The EOS SDK image (set by eos_tap_setup under +eos, PLAN 94): lookups made
+ * from inside it are logged with their result. */
+static char *eos_tap_base;
+static SIZE_T eos_tap_size;
+
+static BOOL eos_tap_caller(void)
+{
+    void *frames[6];
+    USHORT i, n;
+
+    if (!eos_tap_base) return FALSE;
+    n = RtlCaptureStackBackTrace( 1, ARRAY_SIZE(frames), frames, NULL );
+    for (i = 0; i < n; i++)
+        if ((char *)frames[i] >= eos_tap_base && (char *)frames[i] < eos_tap_base + eos_tap_size) return TRUE;
+    return FALSE;
+}
+
+/* PLAN 105 (+eos): where would EAC hook the lookup EOS makes with the magic
+ * module 0xE08?  Not EOS's import slot (PLAN 103).  The code of every
+ * function on that path is recorded when EOS loads and compared at the
+ * lookup; EOS's KERNEL32 GetProcAddress import slot is read there too. */
+struct eos_watch { const WCHAR *dll; const char *func; unsigned char *code; unsigned char before[16]; };
+static struct eos_watch eos_watch[] =
+{
+    { L"kernel32.dll",   "GetProcAddress" },
+    { L"kernelbase.dll", "GetProcAddress" },
+    { L"kernelbase.dll", "GetProcAddressForCaller" },
+    { L"ntdll.dll",      "LdrGetProcedureAddress" },
+    { L"ntdll.dll",      "LdrGetProcedureAddressForCaller" },
+    { L"kernel32.dll",   "GetModuleHandleW" },
+    { L"kernel32.dll",   "LoadLibraryExW" },
+};
+static void **eos_gpa_slot;    /* EOS's KERNEL32 GetProcAddress import slot */
+
+static void *eos_export( const WCHAR *dll, const char *func )
+{
+    UNICODE_STRING us;
+    ANSI_STRING as;
+    HMODULE mod;
+    void *proc = NULL;
+    RtlInitUnicodeString( &us, dll );
+    RtlInitAnsiString( &as, func );
+    if (LdrGetDllHandle( NULL, 0, &us, &mod )) return NULL;
+    if (LdrGetProcedureAddress( mod, &as, 0, &proc )) return NULL;
+    return proc;
+}
+
+static void eos_watch_record( HMODULE eos )
+{
+    const IMAGE_IMPORT_DESCRIPTOR *imp;
+    ULONG size, i;
+
+    for (i = 0; i < ARRAY_SIZE(eos_watch); i++)
+    {
+        if (!(eos_watch[i].code = eos_export( eos_watch[i].dll, eos_watch[i].func ))) continue;
+        memcpy( eos_watch[i].before, eos_watch[i].code, sizeof(eos_watch[i].before) );
+    }
+    if (!(imp = RtlImageDirectoryEntryToData( eos, TRUE, IMAGE_DIRECTORY_ENTRY_IMPORT, &size ))) return;
+    for (; imp->Name; imp++)
+    {
+        const IMAGE_THUNK_DATA64 *names;
+        void **slots;
+        if (_stricmp( get_rva( eos, imp->Name ), "KERNEL32.dll" )) continue;
+        names = get_rva( eos, imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk );
+        slots = get_rva( eos, imp->FirstThunk );
+        for (i = 0; names[i].u1.Ordinal; i++)
+        {
+            if (IMAGE_SNAP_BY_ORDINAL64( names[i].u1.Ordinal )) continue;
+            if (!strcmp( (const char *)((const IMAGE_IMPORT_BY_NAME *)get_rva( eos, (DWORD)names[i].u1.AddressOfData ))->Name, "GetProcAddress" ))
+            {
+                eos_gpa_slot = &slots[i];
+                return;
+            }
+        }
+    }
+}
+
+/* at the 0xE08 lookup: has anything on the lookup path changed since EOS loaded? */
+static void eos_watch_report( const char *when )
+{
+    ULONG i;
+    for (i = 0; i < ARRAY_SIZE(eos_watch); i++)
+    {
+        const unsigned char *b = eos_watch[i].code, *a = eos_watch[i].before;
+        if (!b) { TRACE_(eos)( "eos hook check (%s): %s!%s not found\n", when, debugstr_w(eos_watch[i].dll), eos_watch[i].func ); continue; }
+        TRACE_(eos)( "eos hook check (%s): %s!%s %p %s: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
+                     when, debugstr_w(eos_watch[i].dll), eos_watch[i].func, b,
+                     memcmp( a, b, sizeof(eos_watch[i].before) ) ? "CHANGED" : "unchanged",
+                     b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11] );
+    }
+    if (eos_gpa_slot)
+        TRACE_(eos)( "eos hook check (%s): EOS import slot %p = %p (kernel32 GetProcAddress %p)\n",
+                     when, eos_gpa_slot, *eos_gpa_slot, eos_watch[0].code );
+}
+
+/* WINE_EOS_HOLD_E08=<ms> (diagnostic, +eos only): before answering the 0xE08
+ * lookup, wait up to that long (loader lock released) for anything on the
+ * lookup path to change, in case EAC's client is only late (it reads
+ * /proc/self/maps on a thread while EOS starts).  Logs what changed; the
+ * lookup itself is answered as usual. */
+static void eos_hold_e08(void)
+{
+    WCHAR buf[16];
+    UNICODE_STRING name = RTL_CONSTANT_STRING( L"WINE_EOS_HOLD_E08" ), value = { 0, sizeof(buf), buf };
+    ULONG ms = 0, waited, i;
+    LARGE_INTEGER step;
+
+    if (RtlQueryEnvironmentVariable_U( NULL, &name, &value )) return;
+    for (i = 0; i < value.Length / sizeof(WCHAR) && buf[i] >= '0' && buf[i] <= '9'; i++) ms = ms * 10 + buf[i] - '0';
+    if (!ms || ms > 60000) return;
+    TRACE_(eos)( "eos hold: waiting up to %lu ms for EAC's client\n", ms );
+    step.QuadPart = -100 * 10000;   /* 100 ms */
+    for (waited = 0; waited < ms; waited += 100)
+    {
+        BOOL changed = eos_gpa_slot && *eos_gpa_slot != eos_watch[0].code;
+        for (i = 0; i < ARRAY_SIZE(eos_watch) && !changed; i++)
+            changed = eos_watch[i].code && memcmp( eos_watch[i].before, eos_watch[i].code, sizeof(eos_watch[i].before) );
+        if (changed) { TRACE_(eos)( "eos hold: something changed after %lu ms\n", waited ); break; }
+        NtDelayExecution( FALSE, &step );
+    }
+    eos_watch_report( "after hold" );
+}
+
 /******************************************************************
  *		LdrGetProcedureAddress  (NTDLL.@)
  */
@@ -2250,6 +2582,7 @@ NTSTATUS WINAPI LdrGetProcedureAddress(HMODULE module,
     WINE_MODREF *wm;
     DWORD exp_size;
     NTSTATUS ret = STATUS_PROCEDURE_NOT_FOUND;
+    BOOL hold = FALSE;
 
     RtlEnterCriticalSection( &loader_section );
 
@@ -2271,8 +2604,62 @@ NTSTATUS WINAPI LdrGetProcedureAddress(HMODULE module,
                   ord, debugstr_us(&wm->ldr.FullDllName) );
         }
     }
+    /* +eos: what the EOS SDK looks up, and whether Wine has it (PLAN 94) */
+    if (TRACE_ON(eos) && eos_tap_caller())
+    {
+        TRACE_(eos)( "EOS GetProcAddress %s %s (ordinal %lu) -> %s\n",
+                     wm ? debugstr_us(&wm->ldr.BaseDllName) : "(no module)",
+                     debugstr_a(name ? name->Buffer : NULL), ord, ret ? "NOT FOUND" : "found" );
+        if (!wm)
+        {
+            /* PLAN 96: the handle is not a loaded module.  What is it?  The
+             * raw values, the memory it points to, and its first bytes. */
+            MEMORY_BASIC_INFORMATION mbi;
+            SIZE_T got = 0;
+            NTSTATUS st = NtQueryVirtualMemory( NtCurrentProcess(), module, MemoryBasicInformation, &mbi, sizeof(mbi), &got );
+            TRACE_(eos)( "EOS GetProcAddress: handle %p, name %p (len %u), caller frames below\n",
+                         module, name ? name->Buffer : NULL, name ? name->Length : 0 );
+            if (!st)
+            {
+                TRACE_(eos)( "EOS GetProcAddress: handle memory: base %p alloc %p size %#Ix state %#lx type %#lx (%s) protect %#lx\n",
+                             mbi.BaseAddress, mbi.AllocationBase, mbi.RegionSize, mbi.State, mbi.Type,
+                             mbi.Type == MEM_IMAGE ? "image" : mbi.Type == MEM_MAPPED ? "mapped section" :
+                             mbi.Type == MEM_PRIVATE ? "private" : "free/none", mbi.Protect );
+                if (mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
+                {
+                    const unsigned char *b = module;
+                    TRACE_(eos)( "EOS GetProcAddress: handle bytes %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
+                                 b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15] );
+                }
+            }
+            else TRACE_(eos)( "EOS GetProcAddress: handle memory: query failed %#lx\n", st );
+            /* PLAN 98: 0xE08 in the _53 run, a kernel object handle value.
+             * Which object is it (type and name)? */
+            if ((ULONG_PTR)module < 0x100000 && !((ULONG_PTR)module & 3))
+            {
+                union { OBJECT_TYPE_INFORMATION t; OBJECT_NAME_INFORMATION n; WCHAR buf[300]; } oi;
+                ULONG len;
+                st = NtQueryObject( module, ObjectTypeInformation, &oi, sizeof(oi) - sizeof(WCHAR), &len );
+                TRACE_(eos)( "EOS GetProcAddress: handle object type: %s (status %#lx)\n",
+                             st ? "?" : debugstr_us(&oi.t.TypeName), st );
+                st = NtQueryObject( module, ObjectNameInformation, &oi, sizeof(oi) - sizeof(WCHAR), &len );
+                TRACE_(eos)( "EOS GetProcAddress: handle object name: %s (status %#lx)\n",
+                             st ? "?" : debugstr_us(&oi.n.Name), st );
+            }
+            eos_watch_report( "at the lookup" );
+            hold = (ULONG_PTR)module == 0xE08;
+            {
+                void *frames[8];
+                USHORT i, n = RtlCaptureStackBackTrace( 0, ARRAY_SIZE(frames), frames, NULL );
+                for (i = 0; i < n; i++)
+                    TRACE_(eos)( "EOS GetProcAddress:   frame %u %p%s\n", i, frames[i],
+                                 (char *)frames[i] >= eos_tap_base && (char *)frames[i] < eos_tap_base + eos_tap_size ? " (EOS SDK)" : "" );
+            }
+        }
+    }
 
     RtlLeaveCriticalSection( &loader_section );
+    if (hold) eos_hold_e08();
     return ret;
 }
 
@@ -2428,6 +2815,7 @@ done:
  *
  * Build the module data for a mapped dll.
  */
+static void eos_tap_setup( HMODULE module, const UNICODE_STRING *nt_name );
 static NTSTATUS build_module( LPCWSTR load_path, const UNICODE_STRING *nt_name, void **module,
                               const SECTION_IMAGE_INFORMATION *image_info, const struct file_id *id,
                               DWORD flags, BOOL system, BOOL redirected, WINE_MODREF **pwm )
@@ -2555,6 +2943,7 @@ static NTSTATUS build_module( LPCWSTR load_path, const
     else
     {
         if ((wm->ldr.Flags & LDR_IMAGE_IS_DLL) && TRACE_ON(snoop)) SNOOP_SetupDLL( *module );
+        if (TRACE_ON(eos)) eos_tap_setup( *module, nt_name );
     }
 
     TRACE_(loaddll)( "Loaded %s at %p: %s\n", debugstr_w(wm->ldr.FullDllName.Buffer), *module,
@@ -2567,6 +2956,97 @@ static NTSTATUS build_module( LPCWSTR load_path, const
 }
 
 
+/*
+ * EOS log tap (debugging aid for the FreeBSD port, PLAN 73; only with
+ * WINEDEBUG=+eos).  Epic Online Services writes its log (anti-cheat client
+ * state, Connect login results, ...) only through a callback the game sets
+ * with EOS_Logging_SetCallback, and FromSoftware's games send it nowhere we
+ * can read.  When the native eossdk-win64-shipping.dll loads, its exports
+ * EOS_Logging_SetCallback/SetLogLevel are pointed at the wrappers below:
+ * every EOS log line also goes to the Wine log ("trace:eos"), at
+ * VeryVerbose level, and the game's own callback still gets it.  Nothing
+ * else in EOS or the game changes.
+ */
+typedef struct { const char *Category; const char *Message; int Level; } eos_log_message;
+static void (*eos_game_cb)( const eos_log_message * );
+static int (*eos_real_set_callback)( void (*)( const eos_log_message * ) );
+static int (*eos_real_set_level)( int, int );
+#define EOS_LC_ALL_CATEGORIES 0x7fffffff
+#define EOS_LOG_VERYVERBOSE   600
+
+static void eos_tap_callback( const eos_log_message *m )
+{
+    if (m) TRACE_(eos)( "EOS %d [%s] %s\n", m->Level, m->Category ? m->Category : "?", m->Message ? m->Message : "" );
+    if (eos_game_cb) eos_game_cb( m );
+}
+
+static int eos_tap_set_callback( void (*cb)( const eos_log_message * ) )
+{
+    int r;
+    eos_game_cb = cb;
+    r = eos_real_set_callback( eos_tap_callback );
+    if (eos_real_set_level) eos_real_set_level( EOS_LC_ALL_CATEGORIES, EOS_LOG_VERYVERBOSE );
+    TRACE_(eos)( "game set its EOS log callback %p (result %d); tapping it\n", cb, r );
+    return r;
+}
+
+static int eos_tap_set_level( int category, int level )
+{
+    TRACE_(eos)( "game asked EOS log level %d for category %#x; using %d\n", level, category, EOS_LOG_VERYVERBOSE );
+    return eos_real_set_level( category, level > EOS_LOG_VERYVERBOSE ? level : EOS_LOG_VERYVERBOSE );
+}
+
+static void eos_tap_setup( HMODULE module, const UNICODE_STRING *nt_name )
+{
+    static const WCHAR eossdk[] = L"eossdk-win64-shipping.dll";
+    const IMAGE_EXPORT_DIRECTORY *exports;
+    const WCHAR *base;
+    const DWORD *names;
+    const WORD *ordinals;
+    DWORD *functions, i;
+    ULONG size;
+
+    base = nt_name->Buffer + nt_name->Length / sizeof(WCHAR);
+    while (base > nt_name->Buffer && base[-1] != '\\') base--;
+    if (wcsnicmp( base, eossdk, wcslen( eossdk ) )) return;
+    {
+        IMAGE_NT_HEADERS *nt = RtlImageNtHeader( module );
+        eos_tap_base = (char *)module;            /* lookups from here get logged */
+        eos_tap_size = nt ? nt->OptionalHeader.SizeOfImage : 0;
+    }
+    eos_watch_record( module );
+    if (!(exports = RtlImageDirectoryEntryToData( module, TRUE, IMAGE_DIRECTORY_ENTRY_EXPORT, &size ))) return;
+    functions = get_rva( module, exports->AddressOfFunctions );
+    names = get_rva( module, exports->AddressOfNames );
+    ordinals = get_rva( module, exports->AddressOfNameOrdinals );
+    for (i = 0; i < exports->NumberOfNames; i++)
+    {
+        const char *name = get_rva( module, names[i] );
+        DWORD *slot = &functions[ordinals[i]];
+        void **real, *wrapper, *addr;
+        ULONG_PTR rva;
+        SIZE_T len = sizeof(*slot);
+        ULONG old;
+
+        if (!strcmp( name, "EOS_Logging_SetCallback" )) { real = (void **)&eos_real_set_callback; wrapper = eos_tap_set_callback; }
+        else if (!strcmp( name, "EOS_Logging_SetLogLevel" )) { real = (void **)&eos_real_set_level; wrapper = eos_tap_set_level; }
+        else continue;
+        rva = (char *)wrapper - (char *)module;
+        if ((char *)wrapper < (char *)module || rva > 0xffffffff)
+        {
+            WARN_(eos)( "%s: wrapper out of 32-bit export range, not tapped\n", name );
+            continue;
+        }
+        *real = get_rva( module, *slot );
+        addr = slot;
+        if (NtProtectVirtualMemory( NtCurrentProcess(), &addr, &len, PAGE_READWRITE, &old )) continue;
+        *slot = rva;
+        NtProtectVirtualMemory( NtCurrentProcess(), &addr, &len, old, &old );
+        TRACE_(eos)( "tapped %s (real %p)\n", name, *real );
+    }
+}
+
+
 /*************************************************************************
  *		build_ntdll_module
  *
@@ -3641,6 +4121,48 @@ BOOL load_dll_optiscaler_hack(LPCWSTR name, LPWSTR ove
 
 
 /***********************************************************************
+ *	load_dll_streamline_hack
+ *
+ * Redirect NVIDIA Streamline modules (sl.*.dll) to the upgraded copy that
+ * protonfixes installs when WINE_UPSCALER_REPLACE contains "streamline".
+ * This also covers static imports of sl.interposer.dll, and only applies to
+ * files that exist in the upgraded copy.
+ */
+static BOOL load_dll_streamline_hack( const WCHAR *name, WCHAR *override, DWORD size )
+{
+    static const WCHAR dirW[] = L"\\??\\c:\\windows\\system32\\umu\\streamline\\";
+    static INT enabled = -1;
+    FILE_BASIC_INFORMATION info;
+    UNICODE_STRING overrideW;
+    OBJECT_ATTRIBUTES attr;
+    const WCHAR *base, *p;
+    WCHAR envW[64];
+    size_t len;
+
+    if (enabled == -1)
+        enabled = get_env( L"WINE_UPSCALER_REPLACE", envW, sizeof(envW) ) && wcsstr( envW, L"streamline" );
+    if (!enabled) return FALSE;
+
+    base = name;
+    if ((p = wcsrchr( base, '\\' ))) base = p + 1;
+    if ((p = wcsrchr( base, '/' ))) base = p + 1;
+    len = wcslen( base );
+    if (len < 8 || wcsnicmp( base, L"sl.", 3 ) || wcsicmp( base + len - 4, L".dll" )) return FALSE;
+    if (ARRAY_SIZE(dirW) + len > size) return FALSE;
+
+    swprintf( override, size, L"%s%s", dirW, base );
+    RtlInitUnicodeString( &overrideW, override );
+    InitializeObjectAttributes( &attr, &overrideW, OBJ_CASE_INSENSITIVE, 0, NULL );
+    if (NtQueryAttributesFile( &attr, &info ))
+    {
+        override[0] = 0;
+        return FALSE;
+    }
+    return TRUE;
+}
+
+
+/***********************************************************************
  *	load_dll  (internal)
  *
  * Load a PE style module according to the load order.
@@ -3665,7 +4187,8 @@ static NTSTATUS load_dll( const WCHAR *load_path, cons
 
     if (nts)
     {
-        if ( (do_override = load_dll_optiscaler_hack(libname, override, ARRAY_SIZE(override))) )
+        if ( (do_override = load_dll_optiscaler_hack(libname, override, ARRAY_SIZE(override))) ||
+             (do_override = load_dll_streamline_hack(libname, override, ARRAY_SIZE(override))) )
             FIXME ( "HACK: redirecting %s to %s\n", debugstr_w(libname), debugstr_w(override) );
         nts = find_dll_file( load_path, do_override ? override : libname, &nt_name, pwm, &mapping, &image_info, &id,
                              &redirected, FALSE );
@@ -4386,6 +4909,11 @@ static void free_modref( WINE_MODREF *wm )
     free_tls_slot( &wm->ldr );
     RtlReleaseActivationContext( wm->ldr.ActivationContext );
     NtUnmapViewOfSection( NtCurrentProcess(), wm->ldr.DllBase );
+    if (wm->ai_limit_compute_thunk)
+    {
+        SIZE_T size = 0;
+        NtFreeVirtualMemory( NtCurrentProcess(), &wm->ai_limit_compute_thunk, &size, MEM_RELEASE );
+    }
     if (cached_modref == wm) cached_modref = NULL;
     RtlFreeUnicodeString( &wm->ldr.FullDllName );
     RtlFreeHeap( GetProcessHeap(), 0, wm );
@@ -4767,6 +5295,60 @@ static void release_address_space(void)
 #endif
 }
 
+/***********************************************************************
+ *           load_preload_dlls
+ *
+ * PROTON_PRELOAD_DLLS loads extra DLLs into a process after its own imports
+ * are initialized and before its entry point runs, like a DLL injector would.
+ * Entries are separated by ';'. An "app.exe=" prefix on an entry limits it,
+ * and the entries after it, to processes running app.exe ("*=" applies them
+ * to every process again). Without a prefix, an entry applies to every
+ * process. Paths are Windows paths, or names found through the normal DLL
+ * search order.
+ *
+ * PROTON_PRELOAD_DLLS="MonsterHunterWorld.exe=C:\mods\a.dll;C:\mods\b.dll"
+ */
+static void load_preload_dlls(void)
+{
+    const WCHAR *app = NtCurrentTeb()->Peb->ProcessParameters->ImagePathName.Buffer, *p;
+    UNICODE_STRING value, name;
+    WCHAR *entry, *next, *end, *eq;
+    BOOL applies = TRUE;
+    HMODULE module;
+    NTSTATUS status;
+
+    if (get_env_var( L"PROTON_PRELOAD_DLLS", 0, &value )) return;
+
+    if (app && (p = wcsrchr( app, '\\' ))) app = p + 1;
+    if (app && (p = wcsrchr( app, '/' ))) app = p + 1;
+
+    for (entry = value.Buffer; entry; entry = next)
+    {
+        if ((next = wcschr( entry, ';' ))) *next++ = 0;
+        while (*entry == ' ') entry++;
+
+        if ((eq = wcschr( entry, '=' )))
+        {
+            *eq = 0;
+            for (end = eq; end > entry && end[-1] == ' '; end--) end[-1] = 0;
+            applies = !wcscmp( entry, L"*" ) || (app && !wcsicmp( entry, app ));
+            for (entry = eq + 1; *entry == ' '; entry++) ;
+        }
+        for (end = entry + wcslen( entry ); end > entry && end[-1] == ' '; end--) end[-1] = 0;
+        if (!*entry || !applies) continue;
+
+        RtlInitUnicodeString( &name, entry );
+        if ((status = LdrLoadDll( NULL, 0, &name, &module )))
+            ERR( "PROTON_PRELOAD_DLLS: failed to load %s into %s, status %#lx\n",
+                 debugstr_w(entry), debugstr_w(app), status );
+        else
+            MESSAGE( "wine: PROTON_PRELOAD_DLLS: loaded %s into %s\n", debugstr_w(entry), debugstr_w(app) );
+    }
+
+    RtlFreeHeap( GetProcessHeap(), 0, value.Buffer );
+}
+
+
 /******************************************************************
  *		loader_init
  *
@@ -4936,6 +5518,8 @@ void loader_init( CONTEXT *context, void **entry )
         release_address_space();
         if (wm->ldr.TlsIndex == -1) call_tls_callbacks( wm->ldr.DllBase, DLL_PROCESS_ATTACH );
         if (wm->ldr.ActivationContext) RtlDeactivateActivationContext( 0, cookie );
+
+        load_preload_dlls();
 
         NtQueryInformationProcess( GetCurrentProcess(), ProcessDebugPort, &port, sizeof(port), NULL );
         if (port) process_breakpoint();
