--- utilities.py.orig
+++ utilities.py
@@ -116,6 +116,12 @@
 
 
 def is_driver_loaded(d):
+    if sys.platform.startswith('freebsd'):
+        import subprocess
+        try:
+            return any(subprocess.run(['kldstat', '-q', '-n', m]).returncode == 0 for m in d)
+        except OSError:
+            return False
     try:
         with open('/proc/modules') as f:
             drivers = set([line.partition(' ')[0] for line in f.read().splitlines()])
