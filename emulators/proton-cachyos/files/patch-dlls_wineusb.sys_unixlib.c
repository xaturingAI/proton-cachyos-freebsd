--- dlls/wineusb.sys/unixlib.c.orig	2026-12-13 22:41:15 UTC
+++ dlls/wineusb.sys/unixlib.c
@@ -106,6 +106,33 @@ static bool get_event(struct usb_event *event)
     return true;
 }
 
+#ifdef __FreeBSD__
+/* A keyboard or mouse that Windows code does not need as a raw USB device
+ * (games get them through the normal input path): every interface is HID
+ * and one is a boot keyboard (3/1/1) or boot mouse (3/1/2).  Read from the
+ * cached descriptors, without opening the device: on FreeBSD libusb_open()
+ * of some of them (a Corsair SCIMITAR mouse here) takes ~10 s, which made
+ * every Wine start wait for the driver timeout (PLAN 81). */
+static BOOL usb_is_hid_boot_input(libusb_device *dev)
+{
+    struct libusb_config_descriptor *cfg;
+    BOOL all_hid = TRUE, boot = FALSE;
+    int i;
+
+    if (libusb_get_active_config_descriptor(dev, &cfg)) return FALSE;
+    for (i = 0; i < cfg->bNumInterfaces; i++)
+    {
+        const struct libusb_interface_descriptor *a;
+        if (!cfg->interface[i].num_altsetting) continue;
+        a = &cfg->interface[i].altsetting[0];
+        if (a->bInterfaceClass != 3) all_hid = FALSE;
+        else if (a->bInterfaceSubClass == 1 && (a->bInterfaceProtocol == 1 || a->bInterfaceProtocol == 2)) boot = TRUE;
+    }
+    libusb_free_config_descriptor(cfg);
+    return all_hid && boot;
+}
+#endif
+
 static void add_usb_device(libusb_device *libusb_device)
 {
     struct libusb_config_descriptor *config_desc;
@@ -119,6 +146,13 @@ static void add_usb_device(libusb_device *libusb_devic
     TRACE("Adding new device %p, vendor %04x, product %04x.\n", libusb_device,
             device_desc.idVendor, device_desc.idProduct);
 
+#ifdef __FreeBSD__
+    if (usb_is_hid_boot_input(libusb_device))
+    {
+        TRACE("Skipping HID boot keyboard/mouse %04x:%04x (not opened).\n", device_desc.idVendor, device_desc.idProduct);
+        return;
+    }
+#endif
     if (!(unix_device = calloc(1, sizeof(*unix_device))))
         return;
 
