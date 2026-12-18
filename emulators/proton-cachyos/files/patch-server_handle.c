--- server/handle.c.orig	2026-12-15 02:40:19 UTC
+++ server/handle.c
@@ -437,6 +437,12 @@
     if (!obj->ops->close_handle( obj, process, handle )) return STATUS_HANDLE_NOT_CLOSABLE;
 
     table = handle_is_global(handle) ? global_table : process->handles;
+    /* Closing the last handle of a JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE job that
+     * contains this process terminates the process inside close_handle above,
+     * and close_process_handles() has already released every entry, this one
+     * included. Using the freed table crashed the whole wineserver
+     * (Farlight 84 matchmaking, PLAN.md 37). */
+    if (!table) return STATUS_SUCCESS;
     table->entries[index].ptr = NULL;
     if (index < table->free) table->free = index;
     if (index == table->last) shrink_handle_table( table );
