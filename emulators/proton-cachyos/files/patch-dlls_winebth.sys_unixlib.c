--- dlls/winebth.sys/unixlib.c.orig	2026-12-13 22:41:15 UTC
+++ dlls/winebth.sys/unixlib.c
@@ -23,7 +23,7 @@
 #pragma makedep unix
 #endif
 
-#include <config.h>
+#include "config.h"
 
 #include <stdlib.h>
 #include <stdarg.h>
@@ -108,7 +108,20 @@ static NTSTATUS bluetooth_init ( void *params )
     NTSTATUS status;
 
     dbus_connection = bluez_dbus_init();
+#if defined(__FreeBSD__)
+    /* FreeBSD has no BlueZ (and this build has no libdbus): behave like Windows
+     * with no Bluetooth adapter, i.e. the driver loads and reports no radios,
+     * instead of failing DriverEntry ("ZwLoadDriver failed to create driver
+     * winebth: c00000e5").  Every other unix call already returns
+     * STATUS_NOT_SUPPORTED without a connection, and the event loop thread
+     * ends at once (bluetooth_get_event). */
     if (!dbus_connection)
+    {
+        TRACE( "no BlueZ: Bluetooth bus without radios\n" );
+        return STATUS_SUCCESS;
+    }
+#endif
+    if (!dbus_connection)
         return STATUS_INTERNAL_ERROR;
 
     status = bluez_auth_agent_start( dbus_connection, &bluetooth_auth_agent );
@@ -211,7 +224,7 @@ static NTSTATUS bluetooth_adapter_start_discovery( voi
     struct bluetooth_adapter_start_discovery_params *params = args;
 
     if (!dbus_connection) return STATUS_NOT_SUPPORTED;
-    return bluez_adapter_start_discovery( dbus_connection, params->adapter->str );
+    return bluez_adapter_start_discovery( dbus_connection, params->adapter->str, params->le );
 }
 
 static NTSTATUS bluetooth_adapter_stop_discovery( void *args )
@@ -262,6 +275,14 @@ static NTSTATUS bluetooth_device_start_pairing( void *
     return bluez_device_start_pairing( dbus_connection, bluetooth_watcher, params->device, params->irp );
 }
 
+static NTSTATUS bluetooth_device_connect( void *args )
+{
+    struct bluetooth_device_connect_params *params = args;
+
+    if (!dbus_connection) return STATUS_NOT_SUPPORTED;
+    return bluez_device_connect( dbus_connection, bluetooth_watcher, params->device, params->irp );
+}
+
 static NTSTATUS bluetooth_gatt_service_free( void *args )
 {
     struct bluetooth_gatt_service_free_params *params = args;
@@ -276,7 +297,47 @@ static NTSTATUS bluetooth_gatt_characteristic_free( vo
     return STATUS_SUCCESS;
 }
 
+static NTSTATUS bluetooth_gatt_characteristic_read( void *args )
+{
+    struct bluetooth_gatt_characteristic_read_params *params = args;
+    if (!dbus_connection) return STATUS_NOT_SUPPORTED;
+    return bluez_gatt_characteristic_read( dbus_connection, bluetooth_watcher, params->chrc, params->irp );
+}
 
+static NTSTATUS bluetooth_gatt_characteristic_write( void *args )
+{
+    struct bluetooth_gatt_characteristic_write_params *params = args;
+
+    if (!dbus_connection) return STATUS_NOT_SUPPORTED;
+    return bluez_gatt_characteristic_write( dbus_connection, bluetooth_watcher, params->chrc, params->irp, params->data,
+                                            params->size, params->without_response );
+}
+
+static NTSTATUS bluetooth_gatt_characteristic_set_notify( void *args )
+{
+    struct bluetooth_gatt_characteristic_set_notify_params *params = args;
+
+    if (!dbus_connection) return STATUS_NOT_SUPPORTED;
+    return bluez_gatt_characteristic_set_notify( dbus_connection, bluetooth_watcher, params->chrc, params->irp,
+                                                 params->enable );
+}
+
+static NTSTATUS bluetooth_gatt_characteristic_value_move( void *args )
+{
+    struct bluetooth_gatt_characteristic_value_move_params *params = args;
+    if (!dbus_connection) return STATUS_NOT_SUPPORTED;
+    bluez_gatt_characteristic_value_move( params->val, params->buf );
+    return STATUS_SUCCESS;
+}
+
+static NTSTATUS bluetooth_gatt_characteristic_value_free( void *args )
+{
+    struct bluetooth_gatt_characteristic_value_free_params *params = args;
+    if (!dbus_connection) return STATUS_NOT_SUPPORTED;
+    bluez_gatt_characteristic_value_free( (void *)params->handle );
+    return STATUS_SUCCESS;
+}
+
 static NTSTATUS bluetooth_get_event( void *args )
 {
     struct bluetooth_get_event_params *params = args;
@@ -302,6 +363,7 @@ const unixlib_entry_t __wine_unix_call_funcs[] = {
     bluetooth_device_dup,
     bluetooth_device_disconnect,
     bluetooth_device_start_pairing,
+    bluetooth_device_connect,
 
     bluetooth_auth_agent_enable_incoming,
     bluetooth_auth_send_response,
@@ -309,6 +371,12 @@ const unixlib_entry_t __wine_unix_call_funcs[] = {
     bluetooth_gatt_service_free,
 
     bluetooth_gatt_characteristic_free,
+    bluetooth_gatt_characteristic_read,
+    bluetooth_gatt_characteristic_write,
+    bluetooth_gatt_characteristic_set_notify,
+
+    bluetooth_gatt_characteristic_value_move,
+    bluetooth_gatt_characteristic_value_free,
 
     bluetooth_get_event,
 };
