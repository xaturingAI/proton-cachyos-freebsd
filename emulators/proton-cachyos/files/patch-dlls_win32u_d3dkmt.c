--- dlls/win32u/d3dkmt.c.orig	2026-10-20 11:07:14 UTC
+++ dlls/win32u/d3dkmt.c
@@ -720,6 +720,76 @@ typedef struct _D3DKMT_UMDFILENAMEINFO {
     WCHAR         UmdFileName[MAX_PATH];
 } D3DKMT_UMDFILENAMEINFO;
 
+/* KMTQAITYPE_QUERYREGISTRY input/output, as in the Windows DDK d3dukmdt.h.
+ * Wine's headers lack these. NVIDIA's NGX/DLSS loader (linked into games
+ * such as FINAL FANTASY XIV) asks for the driver store path this way. */
+typedef enum _D3DDDI_QUERYREGISTRY_TYPE {
+    D3DDDI_QUERYREGISTRY_SERVICEKEY      = 0,
+    D3DDDI_QUERYREGISTRY_ADAPTERKEY      = 1,
+    D3DDDI_QUERYREGISTRY_DRIVERSTOREPATH = 2,
+    D3DDDI_QUERYREGISTRY_DRIVERIMAGEPATH = 3,
+    D3DDDI_QUERYREGISTRY_MAX,
+} D3DDDI_QUERYREGISTRY_TYPE;
+
+typedef enum _D3DDDI_QUERYREGISTRY_STATUS {
+    D3DDDI_QUERYREGISTRY_STATUS_SUCCESS         = 0,
+    D3DDDI_QUERYREGISTRY_STATUS_BUFFER_OVERFLOW = 1,
+    D3DDDI_QUERYREGISTRY_STATUS_FAIL            = 2,
+    D3DDDI_QUERYREGISTRY_STATUS_MAX,
+} D3DDDI_QUERYREGISTRY_STATUS;
+
+typedef struct _D3DDDI_QUERYREGISTRY_INFO {
+    D3DDDI_QUERYREGISTRY_TYPE   QueryType;
+    UINT                        QueryFlags;   /* D3DDDI_QUERYREGISTRY_FLAGS */
+    WCHAR                       ValueName[MAX_PATH];
+    ULONG                       ValueType;
+    ULONG                       PhysicalAdapterIndex;
+    ULONG                       OutputValueSize;
+    D3DDDI_QUERYREGISTRY_STATUS Status;
+    union {
+        DWORD  OutputDword;
+        UINT64 OutputQword;
+        WCHAR  OutputString[1];
+        BYTE   OutputBinary[1];
+    };
+} D3DDDI_QUERYREGISTRY_INFO;
+
+/* Answer a registry query like Windows does: always STATUS_SUCCESS for a
+ * well-formed request, with the result in info->Status. Unknown values give
+ * STATUS_FAIL ("not found"); STATUS_NOT_IMPLEMENTED made NGX recurse until
+ * the game's main thread overflowed its stack. */
+static NTSTATUS query_registry_info( D3DDDI_QUERYREGISTRY_INFO *info, UINT size )
+{
+    /* Proton puts NVIDIA's Windows-side DLLs (nvngx*.dll) in system32. */
+    static const char driver_store[] = "C:\\windows\\system32";
+    UINT need = sizeof(driver_store) * sizeof(WCHAR), i;
+    UINT avail = size - offsetof( D3DDDI_QUERYREGISTRY_INFO, OutputDword );
+
+    if (info->OutputValueSize < avail) avail = info->OutputValueSize;
+
+    switch (info->QueryType)
+    {
+    case D3DDDI_QUERYREGISTRY_DRIVERSTOREPATH:
+    case D3DDDI_QUERYREGISTRY_DRIVERIMAGEPATH:
+        info->OutputValueSize = need;
+        if (avail < need)
+        {
+            info->Status = D3DDDI_QUERYREGISTRY_STATUS_BUFFER_OVERFLOW;
+            break;
+        }
+        for (i = 0; i < sizeof(driver_store); i++) info->OutputString[i] = driver_store[i];
+        info->Status = D3DDDI_QUERYREGISTRY_STATUS_SUCCESS;
+        break;
+    default:
+        FIXME( "registry query type %u value %s not found.\n", info->QueryType,
+               debugstr_wn( info->ValueName, MAX_PATH ) );
+        info->OutputValueSize = 0;
+        info->Status = D3DDDI_QUERYREGISTRY_STATUS_FAIL;
+        break;
+    }
+    return STATUS_SUCCESS;
+}
+
 /******************************************************************************
  *           NtGdiDdDDIQueryAdapterInfo    (win32u.@)
  */
@@ -905,6 +975,13 @@ NTSTATUS WINAPI NtGdiDdDDIQueryAdapterInfo( D3DKMT_QUE
         FIXME("KMTQAITYPE_UMDRIVERNAME\n");
 
         return STATUS_NOT_IMPLEMENTED;
+    }
+    case KMTQAITYPE_QUERYREGISTRY:
+    {
+        if (desc->PrivateDriverDataSize < sizeof(D3DDDI_QUERYREGISTRY_INFO))
+            return STATUS_INVALID_PARAMETER;
+        if (!get_d3dkmt_object( desc->hAdapter, D3DKMT_ADAPTER )) return STATUS_INVALID_PARAMETER;
+        return query_registry_info( desc->pPrivateDriverData, desc->PrivateDriverDataSize );
     }
     default:
     {
