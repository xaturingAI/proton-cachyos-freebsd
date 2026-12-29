--- dlls/winebus.sys/bus_sdl.c.orig	2026-12-13 22:41:15 UTC
+++ dlls/winebus.sys/bus_sdl.c
@@ -1132,6 +1132,81 @@ static void process_device_event(SDL_Event *event)
     pthread_mutex_unlock(&sdl_cs);
 }
 
+#ifdef __FreeBSD__
+/* SDL's HIDAPI opens every USB HID device through libusb to read its strings;
+ * on FreeBSD libusb_open() of some keyboards/mice takes ~10 s (a Corsair
+ * SCIMITAR mouse here), so winebus missed the service start timeout on every
+ * Wine start (PLAN 81).  Before SDL starts, list USB devices whose interfaces
+ * are all HID with a boot keyboard/mouse interface (from cached descriptors,
+ * nothing opened) in SDL_HIDAPI_IGNORE_DEVICES; game controllers (vendor
+ * class, or HID without a boot interface) are not listed.  libusb is
+ * loaded at run time; without it nothing changes. */
+#include <libusb.h>
+static void sdl_ignore_hid_boot_inputs(void)
+{
+    int (*p_init)(libusb_context **);
+    void (*p_exit)(libusb_context *);
+    ssize_t (*p_list)(libusb_context *, libusb_device ***);
+    void (*p_free_list)(libusb_device **, int);
+    int (*p_dev_desc)(libusb_device *, struct libusb_device_descriptor *);
+    int (*p_cfg)(libusb_device *, struct libusb_config_descriptor **);
+    void (*p_free_cfg)(struct libusb_config_descriptor *);
+    libusb_context *ctx;
+    libusb_device **list;
+    char buf[1024];
+    const char *old = getenv("SDL_HIDAPI_IGNORE_DEVICES");
+    size_t len = 0;
+    ssize_t n, i;
+    void *lib;
+
+    if (!(lib = dlopen("libusb.so.3", RTLD_NOW))) return;
+    p_init = dlsym(lib, "libusb_init");
+    p_exit = dlsym(lib, "libusb_exit");
+    p_list = dlsym(lib, "libusb_get_device_list");
+    p_free_list = dlsym(lib, "libusb_free_device_list");
+    p_dev_desc = dlsym(lib, "libusb_get_device_descriptor");
+    p_cfg = dlsym(lib, "libusb_get_active_config_descriptor");
+    p_free_cfg = dlsym(lib, "libusb_free_config_descriptor");
+    if (!p_init || !p_exit || !p_list || !p_free_list || !p_dev_desc || !p_cfg || !p_free_cfg || p_init(&ctx))
+    {
+        dlclose(lib);
+        return;
+    }
+    buf[0] = 0;
+    if (old && *old) len = snprintf(buf, sizeof(buf), "%s", old);
+    if ((n = p_list(ctx, &list)) > 0)
+    {
+        for (i = 0; i < n; i++)
+        {
+            struct libusb_device_descriptor dd;
+            struct libusb_config_descriptor *cfg;
+            int all_hid = 1, boot = 0, k;
+
+            if (p_dev_desc(list[i], &dd) || p_cfg(list[i], &cfg)) continue;
+            for (k = 0; k < cfg->bNumInterfaces; k++)
+            {
+                const struct libusb_interface_descriptor *a;
+                if (!cfg->interface[k].num_altsetting) continue;
+                a = &cfg->interface[k].altsetting[0];
+                if (a->bInterfaceClass != 3) all_hid = 0;
+                else if (a->bInterfaceSubClass == 1 && (a->bInterfaceProtocol == 1 || a->bInterfaceProtocol == 2)) boot = 1;
+            }
+            p_free_cfg(cfg);
+            if (all_hid && boot && len + 16 < sizeof(buf))
+                len += snprintf(buf + len, sizeof(buf) - len, "%s0x%04x/0x%04x", len ? "," : "", dd.idVendor, dd.idProduct);
+        }
+        p_free_list(list, 1);
+    }
+    p_exit(ctx);
+    dlclose(lib);
+    if (len)
+    {
+        setenv("SDL_HIDAPI_IGNORE_DEVICES", buf, 1);
+        TRACE("SDL_HIDAPI_IGNORE_DEVICES=%s\n", buf);
+    }
+}
+#endif
+
 NTSTATUS sdl_bus_init(void *args)
 {
     const char *mapping;
@@ -1140,6 +1215,9 @@ NTSTATUS sdl_bus_init(void *args)
     TRACE("args %p\n", args);
 
     options = (struct bus_options *)args;
+#ifdef __FreeBSD__
+    sdl_ignore_hid_boot_inputs();
+#endif
 
     if (!(sdl_handle = dlopen(SONAME_LIBSDL2, RTLD_NOW)))
     {
