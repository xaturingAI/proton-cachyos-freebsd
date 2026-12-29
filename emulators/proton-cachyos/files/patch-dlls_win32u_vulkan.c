--- dlls/win32u/vulkan.c.orig	2026-12-13 22:41:15 UTC
+++ dlls/win32u/vulkan.c
@@ -30,6 +30,10 @@
 #include <unistd.h>
 #include <assert.h>
 
+#if defined(__FreeBSD__)
+#include <sys/thr.h>
+#endif
+
 #include "ntstatus.h"
 #define WIN32_NO_STATUS
 #include "win32u_private.h"
@@ -113,6 +117,9 @@ struct instance
 
     struct rb_tree objects;
     pthread_rwlock_t objects_lock;
+
+    BOOL nvidia_wayland;            /* host instance uses Wayland WSI with the NVIDIA proprietary driver */
+    BOOL nvidia_wayland_surface;    /* a host Wayland surface was created on this instance */
 };
 
 static struct instance *instance_from_handle( VkInstance handle )
@@ -121,6 +128,104 @@ static struct instance *instance_from_handle( VkInstan
     return CONTAINING_RECORD( object, struct instance, obj );
 }
 
+/* The NVIDIA proprietary driver creates its Wayland WSI state with the first
+ * Wayland surface of a VkInstance. That state loads libwayland-client into a
+ * process-global function table, and destroying the VkInstance dlcloses the
+ * library and clears the table, even while other instances still use it.
+ * Their next surface call then jumps to a NULL wl_display_create_queue.
+ *
+ * Defer host destruction of such instances while another one is alive, and
+ * destroy them all once the last one goes away. Every host instance destroy
+ * and every first surface creation runs under nvidia_wayland_lock, so the
+ * table is never cleared while it is filled for a live instance. */
+struct deferred_host_instance
+{
+    struct list entry;
+    VkInstance host_instance;
+    PFN_vkDestroyInstance p_vkDestroyInstance;
+};
+
+static pthread_mutex_t nvidia_wayland_lock = PTHREAD_MUTEX_INITIALIZER;
+static struct list nvidia_wayland_deferred = LIST_INIT( nvidia_wayland_deferred );
+static unsigned int nvidia_wayland_live;
+
+static BOOL instance_uses_nvidia_wayland( struct vulkan_instance *instance )
+{
+    PFN_vkGetPhysicalDeviceProperties2 get_properties2;
+    const char *env;
+    unsigned int i;
+
+    if (!instance->extensions.has_VK_KHR_wayland_surface) return FALSE;
+    if ((env = getenv( "WINE_VK_NO_NVIDIA_WAYLAND_INSTANCE_DEFER" )) && atoi( env )) return FALSE;
+
+    if (instance->extensions.has_VK_KHR_get_physical_device_properties2)
+        get_properties2 = instance->p_vkGetPhysicalDeviceProperties2KHR;
+    else if (instance->api_version >= VK_API_VERSION_1_1)
+        get_properties2 = instance->p_vkGetPhysicalDeviceProperties2;
+    else
+        get_properties2 = NULL;
+
+    for (i = 0; i < instance->physical_device_count; i++)
+    {
+        VkPhysicalDevice host_physical_device = instance->physical_devices[i].host.physical_device;
+        VkPhysicalDeviceDriverProperties driver_props = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
+        VkPhysicalDeviceProperties2 props = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver_props};
+
+        if (get_properties2 && instance->physical_devices[i].api_version >= VK_API_VERSION_1_2)
+        {
+            get_properties2( host_physical_device, &props );
+            if (driver_props.driverID == VK_DRIVER_ID_NVIDIA_PROPRIETARY) return TRUE;
+        }
+        else
+        {
+            instance->p_vkGetPhysicalDeviceProperties( host_physical_device, &props.properties );
+            if (props.properties.vendorID == 0x10de) return TRUE;
+        }
+    }
+
+    return FALSE;
+}
+
+static void destroy_host_instance( struct instance *instance )
+{
+    struct deferred_host_instance *deferred, *next;
+
+    if (!instance->nvidia_wayland)
+    {
+        instance->obj.p_vkDestroyInstance( instance->obj.host.instance, NULL /* allocator */ );
+        return;
+    }
+
+    pthread_mutex_lock( &nvidia_wayland_lock );
+    if (instance->nvidia_wayland_surface && --nvidia_wayland_live)
+    {
+        if ((deferred = malloc( sizeof(*deferred) )))
+        {
+            TRACE( "Deferring destruction of host instance %p, %u NVIDIA Wayland instances alive.\n",
+                   instance->obj.host.instance, nvidia_wayland_live );
+            deferred->host_instance = instance->obj.host.instance;
+            deferred->p_vkDestroyInstance = instance->obj.p_vkDestroyInstance;
+            list_add_tail( &nvidia_wayland_deferred, &deferred->entry );
+            pthread_mutex_unlock( &nvidia_wayland_lock );
+            return;
+        }
+        ERR( "Failed to defer destruction of host instance %p.\n", instance->obj.host.instance );
+    }
+
+    instance->obj.p_vkDestroyInstance( instance->obj.host.instance, NULL /* allocator */ );
+    if (!nvidia_wayland_live)
+    {
+        LIST_FOR_EACH_ENTRY_SAFE( deferred, next, &nvidia_wayland_deferred, struct deferred_host_instance, entry )
+        {
+            TRACE( "Destroying deferred host instance %p.\n", deferred->host_instance );
+            list_remove( &deferred->entry );
+            deferred->p_vkDestroyInstance( deferred->host_instance, NULL /* allocator */ );
+            free( deferred );
+        }
+    }
+    pthread_mutex_unlock( &nvidia_wayland_lock );
+}
+
 struct device_memory
 {
     struct vulkan_device_memory obj;
@@ -694,7 +799,14 @@ static void *signaller_worker( void *arg )
 
 static void *signaller_worker( void *arg )
 {
+#if defined(__FreeBSD__)
+    // From server.c get_unix_tid function
+    long lwpid;
+    thr_self(&lwpid);
+    int unix_tid = lwpid;
+#else
     int unix_tid = gettid();
+#endif
     struct vulkan_device *device = arg;
     struct semaphore *sem;
     VkSemaphoreWaitInfo wait_info = { 0 };
@@ -1294,6 +1406,8 @@ static VkResult win32u_vkCreateInstance( const VkInsta
      */
     if ((res = init_physical_devices( &instance->obj, physical_devices ))) goto failed;
 
+    instance->nvidia_wayland = instance_uses_nvidia_wayland( &instance->obj );
+
     TRACE( "Created instance %p, host_instance %p.\n", instance, instance->obj.host.instance );
     for (i = 0; i < instance->obj.physical_device_count; i++)
     {
@@ -1321,7 +1435,7 @@ static void win32u_vkDestroyInstance( VkInstance clien
 
     if (!instance) return;
 
-    instance->obj.p_vkDestroyInstance( instance->obj.host.instance, NULL /* allocator */ );
+    destroy_host_instance( instance );
     for (int i = 0; i < instance->obj.physical_device_count; i++)
         vulkan_instance_remove_object( &instance->obj, &instance->obj.physical_devices[i].obj );
     vulkan_instance_remove_object( &instance->obj, &instance->obj.obj );
@@ -2354,6 +2468,8 @@ static VkResult win32u_vkCreateWin32SurfaceKHR( VkInst
                                                 const VkAllocationCallbacks *allocator, VkSurfaceKHR *ret )
 {
     struct vulkan_instance *instance = vulkan_instance_from_handle( client_instance );
+    struct instance *win32u_instance = CONTAINING_RECORD( instance, struct instance, obj );
+    BOOL nvidia_wayland_locked = FALSE;
     VkSurfaceKHR host_surface;
     struct surface *surface;
     HWND dummy = NULL;
@@ -2375,13 +2491,27 @@ static VkResult win32u_vkCreateWin32SurfaceKHR( VkInst
         surface->hwnd = dummy;
     }
 
+    if (win32u_instance->nvidia_wayland)
+    {
+        pthread_mutex_lock( &nvidia_wayland_lock );
+        if (win32u_instance->nvidia_wayland_surface) pthread_mutex_unlock( &nvidia_wayland_lock );
+        else nvidia_wayland_locked = TRUE;
+    }
+
     if ((res = driver_funcs->p_vulkan_surface_create( surface->hwnd, fshack_enabled, instance,
                                                       &host_surface, &surface->client )))
     {
+        if (nvidia_wayland_locked) pthread_mutex_unlock( &nvidia_wayland_lock );
         if (dummy) NtUserDestroyWindow( dummy );
         free( surface );
         return res;
     }
+    if (nvidia_wayland_locked)
+    {
+        win32u_instance->nvidia_wayland_surface = TRUE;
+        nvidia_wayland_live++;
+        pthread_mutex_unlock( &nvidia_wayland_lock );
+    }
     add_window_client_surface( surface->hwnd, surface->client );
     set_window_pixel_format( surface->hwnd, -1, TRUE );
 
@@ -2611,15 +2741,55 @@ static void win32u_vkGetPhysicalDeviceProperties2KHR( 
     get_physical_device_properties2( physical_device, properties2, physical_device->instance->p_vkGetPhysicalDeviceProperties2KHR );
 }
 
+/* Windows drivers report B8G8R8A8_UNORM first, and some applications such as
+ * RuneScape blindly use the first format. Host drivers order the list
+ * differently between X11 and Wayland, sometimes with an _SRGB format first,
+ * so move B8G8R8A8_UNORM to the front to match Windows. */
+static BOOL is_windows_default_surface_format( const VkSurfaceFormatKHR *format )
+{
+    return format->format == VK_FORMAT_B8G8R8A8_UNORM && format->colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
+}
+
+static void sort_surface_formats( VkSurfaceFormatKHR *formats, uint32_t count )
+{
+    VkSurfaceFormatKHR format;
+    uint32_t i;
+
+    for (i = 1; i < count; i++) if (is_windows_default_surface_format( &formats[i] )) break;
+    if (i >= count) return;
+
+    format = formats[i];
+    memmove( formats + 1, formats, i * sizeof(*formats) );
+    formats[0] = format;
+}
+
+static void sort_surface_formats2( VkSurfaceFormat2KHR *formats, uint32_t count )
+{
+    VkSurfaceFormat2KHR format;
+    uint32_t i;
+
+    /* extension structs are filled per entry, keep the host order if any are chained */
+    for (i = 0; i < count; i++) if (formats[i].pNext) return;
+    for (i = 1; i < count; i++) if (is_windows_default_surface_format( &formats[i].surfaceFormat )) break;
+    if (i >= count) return;
+
+    format = formats[i];
+    memmove( formats + 1, formats, i * sizeof(*formats) );
+    formats[0] = format;
+}
+
 static VkResult win32u_vkGetPhysicalDeviceSurfaceFormatsKHR( VkPhysicalDevice client_physical_device, VkSurfaceKHR client_surface,
                                                              uint32_t *format_count, VkSurfaceFormatKHR *formats )
 {
     struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
     struct surface *surface = surface_from_handle( client_surface );
     struct vulkan_instance *instance = physical_device->instance;
+    VkResult res;
 
-    return instance->p_vkGetPhysicalDeviceSurfaceFormatsKHR( physical_device->host.physical_device,
-                                                             surface->obj.host.surface, format_count, formats );
+    res = instance->p_vkGetPhysicalDeviceSurfaceFormatsKHR( physical_device->host.physical_device,
+                                                            surface->obj.host.surface, format_count, formats );
+    if (res == VK_SUCCESS && formats) sort_surface_formats( formats, *format_count );
+    return res;
 }
 
 static VkResult win32u_vkGetPhysicalDeviceSurfaceFormats2KHR( VkPhysicalDevice client_physical_device, const VkPhysicalDeviceSurfaceInfo2KHR *surface_info,
@@ -2652,8 +2822,10 @@ static VkResult win32u_vkGetPhysicalDeviceSurfaceForma
 
     surface_info_host.surface = surface->obj.host.surface;
 
-    return instance->p_vkGetPhysicalDeviceSurfaceFormats2KHR( physical_device->host.physical_device,
-                                                                 &surface_info_host, format_count, formats );
+    res = instance->p_vkGetPhysicalDeviceSurfaceFormats2KHR( physical_device->host.physical_device,
+                                                             &surface_info_host, format_count, formats );
+    if (res == VK_SUCCESS && formats) sort_surface_formats2( formats, *format_count );
+    return res;
 }
 
 static VkBool32 win32u_vkGetPhysicalDeviceWin32PresentationSupportKHR( VkPhysicalDevice client_physical_device, uint32_t queue )
@@ -3420,6 +3592,76 @@ static VkResult win32u_vkSetLatencySleepModeNV(VkDevic
     return vk_device->p_vkSetLatencySleepModeNV(vk_device->host.device, vk_swapchain->obj.host.swapchain, &sleep_mode_info_host);
 }
 
+/* copies of the structures in front of a VkImageFormatListCreateInfo in a swapchain's pNext chain */
+union fs_hack_chain_copy
+{
+    VkBaseOutStructure header;
+    VkSwapchainLatencyCreateInfoNV latency;
+    VkSwapchainPresentModesCreateInfoEXT present_modes;
+    VkSwapchainPresentScalingCreateInfoEXT present_scaling;
+    VkDeviceGroupSwapchainCreateInfoKHR device_group;
+    VkImageCompressionControlEXT compression;
+    VkSwapchainPresentBarrierCreateInfoNV present_barrier;
+};
+
+static size_t fs_hack_chain_struct_size( VkStructureType type )
+{
+    switch (type)
+    {
+    case VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV: return sizeof(VkSwapchainLatencyCreateInfoNV);
+    case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_EXT: return sizeof(VkSwapchainPresentModesCreateInfoEXT);
+    case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_SCALING_CREATE_INFO_EXT: return sizeof(VkSwapchainPresentScalingCreateInfoEXT);
+    case VK_STRUCTURE_TYPE_DEVICE_GROUP_SWAPCHAIN_CREATE_INFO_KHR: return sizeof(VkDeviceGroupSwapchainCreateInfoKHR);
+    case VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT: return sizeof(VkImageCompressionControlEXT);
+    case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_BARRIER_CREATE_INFO_NV: return sizeof(VkSwapchainPresentBarrierCreateInfoNV);
+    default: return 0;
+    }
+}
+
+/* The host swapchain of the fullscreen hack has a format and usage of its own and is
+ * only written by our blit, the application gets the user images. Leave out the
+ * application's VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR and its view format list
+ * (DXVK sets both since its commit 14ac1eb1), else the host swapchain is created mutable
+ * with views of the application's formats, or, when the list was left out of the chain,
+ * mutable without the list that the flag requires. */
+static void fs_hack_remove_mutable_format( VkSwapchainCreateInfoKHR *info, union fs_hack_chain_copy *copies,
+                                           UINT max_copies )
+{
+    VkBaseOutStructure *prev = (VkBaseOutStructure *)info;
+    const VkBaseInStructure *next;
+    UINT count = 0;
+
+    if (!(info->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR)) return;
+
+    for (next = info->pNext; next; next = next->pNext)
+        if (next->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) break;
+
+    if (next)
+    {
+        /* the structures in front of the list are the application's, relink copies of them */
+        for (next = info->pNext; next->sType != VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO; next = next->pNext)
+        {
+            if (!fs_hack_chain_struct_size( next->sType ) || ++count > max_copies)
+            {
+                FIXME( "Structure %#x in front of the view format list, keeping the mutable format.\n", next->sType );
+                return;
+            }
+        }
+
+        count = 0;
+        for (next = info->pNext; next->sType != VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO; next = next->pNext)
+        {
+            memcpy( &copies[count], next, fs_hack_chain_struct_size( next->sType ) );
+            prev->pNext = &copies[count].header;
+            prev = &copies[count++].header;
+        }
+        prev->pNext = (VkBaseOutStructure *)next->pNext;
+    }
+
+    TRACE( "Leaving out the application's mutable format.\n" );
+    info->flags &= ~VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
+}
+
 static BOOL surface_get_fshack_dpi( struct surface *surface )
 {
     UINT dpi = NtUserGetDpiForWindow( surface->hwnd ), raw = NtUserGetWinMonitorDpi( surface->hwnd, MDT_RAW_DPI );
@@ -3437,6 +3679,7 @@ static VkResult win32u_vkCreateSwapchainKHR( VkDevice 
     struct vulkan_physical_device *physical_device = device->physical_device;
     struct vulkan_instance *instance = physical_device->instance;
     VkSwapchainCreateInfoKHR create_info_host = *create_info;
+    union fs_hack_chain_copy chain_copies[8];
     VkSurfaceCapabilitiesKHR capabilities;
     VkSwapchainKHR host_swapchain;
     uint32_t format_count = 0;
@@ -3504,6 +3747,8 @@ static VkResult win32u_vkCreateSwapchainKHR( VkDevice 
         if (create_info->imageFormat != VK_FORMAT_B8G8R8A8_UNORM && create_info->imageFormat != VK_FORMAT_B8G8R8A8_SRGB)
             FIXME( "swapchain image format is not BGRA8 UNORM/SRGB. Things may go badly. %d\n",
                    create_info_host.imageFormat );
+
+        fs_hack_remove_mutable_format( &create_info_host, chain_copies, ARRAY_SIZE(chain_copies) );
     }
 
     /* check if the new colorspace works with the provided format */
