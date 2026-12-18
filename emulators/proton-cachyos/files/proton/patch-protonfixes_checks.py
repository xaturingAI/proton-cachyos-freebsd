--- protonfixes/checks.py.orig
+++ protonfixes/checks.py
@@ -1,5 +1,8 @@
 """Run some tests and generate warnings for proton configuration issues"""
 
+import subprocess
+import sys
+
 from .logger import log
 
 
@@ -14,11 +17,17 @@
     https://github.com/zfigura/wine/blob/esync/README.esync
     """
 
-    with open('/proc/sys/fs/file-max', encoding='ascii') as fsmax:
-        max_files = fsmax.readline()
-        if int(max_files) < 8192:
-            log.warn(warning)
-            return False
+    try:
+        if sys.platform.startswith('freebsd'):
+            max_files = subprocess.check_output(['sysctl', '-n', 'kern.maxfiles'], text=True)
+        else:
+            with open('/proc/sys/fs/file-max', encoding='ascii') as fsmax:
+                max_files = fsmax.readline()
+    except (OSError, subprocess.CalledProcessError):
+        return True
+    if int(max_files) < 8192:
+        log.warn(warning)
+        return False
     return True
 
 
