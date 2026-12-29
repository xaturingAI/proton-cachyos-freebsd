--- dlls/ntdll/unix/sync.c.orig
+++ dlls/ntdll/unix/sync.c
@@ -3095,6 +3095,10 @@
 {
     unsigned int ret;
 
+    /* Hearth PLAN 138: the name, as NtOpenEvent/NtOpenMutant trace theirs.
+     * EOS decides "Anti-cheat client not available" without the 0xE08
+     * lookup; +sync shows which named objects it opens first. */
+    TRACE( "access %#x, name %s\n", access, attr ? debugstr_us(attr->ObjectName) : "(null)" );
     *handle = 0;
     if ((ret = validate_open_object_attributes( attr ))) return ret;
 
