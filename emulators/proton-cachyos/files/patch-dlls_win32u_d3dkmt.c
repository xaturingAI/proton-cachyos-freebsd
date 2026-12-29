--- dlls/win32u/d3dkmt.c.orig	2026-12-13 22:41:15 UTC
+++ dlls/win32u/d3dkmt.c
@@ -31,6 +31,7 @@
 #include "win32u_private.h"
 #include "ntuser_private.h"
 #include "d3dkmdt.h"
+#include "winternl.h"
 
 #include <d3d9types.h>
 #include <dxgi.h>
@@ -213,6 +214,19 @@ static NTSTATUS init_handle_table(void)
     return STATUS_SUCCESS;
 }
 
+static void utf8_to_wchar_truncated( const char *src, WCHAR *dest, size_t dest_len )
+{
+    ULONG written = 0;
+    NTSTATUS status;
+
+    if (!dest_len) return;
+    dest[0] = 0; /* defined result even if the call below fails outright */
+
+    status = RtlUTF8ToUnicodeN( dest, (ULONG)(dest_len * sizeof(WCHAR)), &written,
+                                 src, (ULONG)(strlen( src ) + 1) );
+    if (status == STATUS_BUFFER_TOO_SMALL) dest[dest_len - 1] = 0; /* force-terminate on truncation */
+}
+
 static struct d3dkmt_object **grow_handle_table(void)
 {
     size_t old_capacity = objects_end - objects, max_capacity = handle_to_index( D3DKMT_HANDLE_BIT - 1 );
@@ -720,6 +734,76 @@ typedef struct _D3DKMT_UMDFILENAMEINFO {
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
@@ -808,6 +892,7 @@ NTSTATUS WINAPI NtGdiDdDDIQueryAdapterInfo( D3DKMT_QUE
         struct vulkan_physical_device *physical_device;
         struct vulkan_instance *instance;
         const char *e;
+        UINT32 fsr4_family = 0, fsr4_revision = 0;
 
         TRACE("size %x\n", desc->PrivateDriverDataSize);
 
@@ -838,6 +923,33 @@ NTSTATUS WINAPI NtGdiDdDDIQueryAdapterInfo( D3DKMT_QUE
         if (properties2.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
             rdna2 = FALSE;
 
+        /* FSR4 model selection override (FSR4_MODEL, like FSR4_UPGRADE below).
+         * The FSR4 provider DLL (amdxcffx64.dll) asks for the ASIC family/revision
+         * with the 0x260-byte UMDRIVERPRIVATE query and, when that returns
+         * STATUS_BUFFER_TOO_SMALL (which is what we do below, see the AGS note),
+         * falls back to this 0x4360 ADL query and reads family/revision from
+         * info[0]. The provider IsSupported gates then select the model from that
+         * pair (INT8 = family 0x91, INT8 Lite = 0x96, INT8 RDNA2 = 0x8f, FP8 =
+         * 0x98), so overriding it here is enough to force a model. The 0x260
+         * query is deliberately left untouched. */
+        if (properties2.properties.vendorID == 0x1002)
+        {
+            e = getenv( "FSR4_MODEL" );
+            if (!e || !*e) e = getenv( "PROTON_FSR4_MODEL" ); /* alias */
+            if (e && *e)
+            {
+                if (!strcmp( e, "fp8" ))             { fsr4_family = 0x98; fsr4_revision = 0x51; } /* gfx12 */
+                else if (!strcmp( e, "int8" ))       { fsr4_family = 0x91; fsr4_revision = 0x1;  } /* gfx11 */
+                else if (!strcmp( e, "int8_lite" ))  { fsr4_family = 0x96; fsr4_revision = 0x1;  } /* gfx11.5, FSR 4.1.2+ */
+                else if (!strcmp( e, "int8_rdna2" )) { fsr4_family = 0x8f; fsr4_revision = 0x28; } /* gfx10.3 */
+                else WARN( "Unknown FSR4_MODEL value '%s'.\n", e );
+
+                if (fsr4_family)
+                    TRACE( "UMDRIVERPRIVATE 0x4360: FSR4_MODEL=%s, spoofing ASIC family 0x%x revision 0x%x\n",
+                           e, fsr4_family, fsr4_revision );
+            }
+        }
+
         /* AGS has a bug where it reads uninitialized memory with the small private data */
         if (properties2.properties.vendorID == 0x1002 && desc->PrivateDriverDataSize == 0x260)
             return STATUS_BUFFER_TOO_SMALL;
@@ -871,6 +983,12 @@ NTSTATUS WINAPI NtGdiDdDDIQueryAdapterInfo( D3DKMT_QUE
                 data->info[0].adapterRevision = 0x3;
             }
 
+            if (fsr4_family)
+            {
+                data->info[0].adapterFamily = fsr4_family;
+                data->info[0].adapterRevision = fsr4_revision;
+            }
+
             return STATUS_SUCCESS;
         }
 
@@ -905,6 +1023,105 @@ NTSTATUS WINAPI NtGdiDdDDIQueryAdapterInfo( D3DKMT_QUE
         FIXME("KMTQAITYPE_UMDRIVERNAME\n");
 
         return STATUS_NOT_IMPLEMENTED;
+    }
+    case KMTQAITYPE_QUERYREGISTRY:
+    {
+        if (desc->PrivateDriverDataSize < sizeof(D3DDDI_QUERYREGISTRY_INFO))
+            return STATUS_INVALID_PARAMETER;
+        if (!get_d3dkmt_object( desc->hAdapter, D3DKMT_ADAPTER )) return STATUS_INVALID_PARAMETER;
+        return query_registry_info( desc->pPrivateDriverData, desc->PrivateDriverDataSize );
+    }
+    case KMTQAITYPE_ADAPTERTYPE:
+    {
+        struct vulkan_physical_device *physical_device;
+        VkPhysicalDeviceProperties2KHR properties2;
+        VkQueueFamilyProperties queue_families[32];
+        uint32_t queue_family_count = ARRAY_SIZE(queue_families);
+        struct vulkan_instance *instance;
+        D3DKMT_ADAPTERTYPE *value;
+        BOOL has_graphics_queue = FALSE;
+        unsigned int i;
+
+        if (!(adapter = get_d3dkmt_object( desc->hAdapter, D3DKMT_ADAPTER ))) return STATUS_INVALID_PARAMETER;
+        if (!(physical_device = adapter->physical_device)) return STATUS_INVALID_PARAMETER;
+        instance = physical_device->instance;
+
+        value = desc->pPrivateDriverData;
+
+        memset( &properties2, 0, sizeof(properties2) );
+        properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2_KHR;
+        instance->p_vkGetPhysicalDeviceProperties2KHR( physical_device->host.physical_device, &properties2 );
+
+        instance->p_vkGetPhysicalDeviceQueueFamilyProperties( physical_device->host.physical_device, &queue_family_count, queue_families );
+        if (queue_family_count > ARRAY_SIZE(queue_families)) queue_family_count = ARRAY_SIZE(queue_families);
+        for (i = 0; i < queue_family_count; i++)
+        {
+            if (queue_families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
+            {
+                has_graphics_queue = TRUE;
+                break;
+            }
+        }
+
+        memset( value, 0, sizeof(*value) );
+
+        value->RenderSupported = 1;
+        value->DisplaySupported = 0;
+        value->SoftwareDevice = (properties2.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU);
+        value->HybridIntegrated = (properties2.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
+        value->ComputeOnly = !has_graphics_queue;
+
+        return STATUS_SUCCESS;
+    }
+    case KMTQAITYPE_ADAPTERREGISTRYINFO:
+    {
+        VkPhysicalDeviceDriverPropertiesKHR driverProperties;
+        struct vulkan_physical_device *physical_device;
+        VkPhysicalDeviceProperties2KHR properties2;
+        struct vulkan_instance *instance;
+        D3DKMT_ADAPTERREGISTRYINFO *reg;
+
+        if (!(adapter = get_d3dkmt_object( desc->hAdapter, D3DKMT_ADAPTER ))) return STATUS_INVALID_PARAMETER;
+        if (!(physical_device = adapter->physical_device)) return STATUS_INVALID_PARAMETER;
+        instance = physical_device->instance;
+
+        reg = desc->pPrivateDriverData;
+
+        memset( &driverProperties, 0, sizeof(driverProperties) );
+        memset( &properties2, 0, sizeof(properties2) );
+        driverProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES_KHR;
+        properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2_KHR;
+        properties2.pNext = &driverProperties;
+        instance->p_vkGetPhysicalDeviceProperties2KHR( physical_device->host.physical_device, &properties2 );
+
+        utf8_to_wchar_truncated( properties2.properties.deviceName,
+                                  reg->AdapterString, ARRAY_SIZE(reg->AdapterString) );
+        lstrcpyW( reg->ChipType, reg->AdapterString );
+
+        if (driverProperties.driverInfo[0])
+            utf8_to_wchar_truncated( driverProperties.driverInfo,
+                                      reg->BiosString, ARRAY_SIZE(reg->BiosString) );
+        else
+            lstrcpyW( reg->BiosString, reg->AdapterString );
+        reg->DacType[0] = 0;
+
+        return STATUS_SUCCESS;
+    }
+    case KMTQAITYPE_UMOPENGLINFO:
+    {
+        static const WCHAR opengl_dll[] = {'o','p','e','n','g','l','3','2','.','d','l','l',0};
+        struct vulkan_physical_device *physical_device;
+        D3DKMT_OPENGLINFO *gl_info;
+
+        if (!(adapter = get_d3dkmt_object( desc->hAdapter, D3DKMT_ADAPTER ))) return STATUS_INVALID_PARAMETER;
+        if (!(physical_device = adapter->physical_device)) return STATUS_INVALID_PARAMETER;
+
+        gl_info = desc->pPrivateDriverData;
+
+        lstrcpyW( gl_info->UMOpenglICDFileName, opengl_dll );
+        gl_info->Version = 5;
+
+        return STATUS_SUCCESS;
     }
     default:
     {
