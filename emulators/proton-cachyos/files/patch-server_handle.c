--- server/handle.c.orig	2026-12-13 22:41:15 UTC
+++ server/handle.c
@@ -252,6 +252,33 @@ static obj_handle_t alloc_entry( struct handle_table *
     return index_to_handle(i);
 }
 
+/* PLAN 99: WINESERVER_TRACE_HANDLE=<hex> logs every creation and close of
+ * that handle value in any process, with the object's type and name, to
+ * the server's stderr (Proton log).  Diagnostic only; unset = no cost. */
+static void trace_handle( const char *what, struct process *process, obj_handle_t handle, struct object *obj )
+{
+    static int init;
+    static unsigned int traced;
+    if (!init)
+    {
+        const char *e = getenv( "WINESERVER_TRACE_HANDLE" );
+        traced = e ? strtoul( e, NULL, 16 ) : 0;
+        init = 1;
+    }
+    if (!traced || handle != traced) return;
+    fprintf( stderr, "wineserver: handle %04x %s in process %04x: type ", handle, what, process ? process->id : 0 );
+    if (obj && obj->ops->type)
+    {
+        const WCHAR *n = obj->ops->type->name.str;
+        data_size_t i;
+        for (i = 0; i < obj->ops->type->name.len / sizeof(WCHAR); i++) fputc( n[i] < 0x80 ? n[i] : '?', stderr );
+    }
+    else fputs( "?", stderr );
+    fputc( ' ', stderr );
+    if (obj) dump_object_name( obj );
+    fputc( '\n', stderr );
+}
+
 /* allocate a handle for an object, incrementing its refcount */
 static obj_handle_t alloc_handle_entry( struct process *process, void *ptr,
                                         unsigned int access, unsigned int attr )
@@ -265,7 +292,11 @@ static obj_handle_t alloc_handle_entry( struct process
         set_error( STATUS_PROCESS_IS_TERMINATING );
         return 0;
     }
-    return alloc_entry( process->handles, obj, access );
+    {
+        obj_handle_t h = alloc_entry( process->handles, obj, access );
+        trace_handle( "created", process, h, obj );
+        return h;
+    }
 }
 
 /* allocate a handle for an object, incrementing its refcount */
@@ -435,8 +466,15 @@ unsigned int close_handle( struct process *process, ob
     if (entry->access & RESERVED_CLOSE_PROTECT) return STATUS_HANDLE_NOT_CLOSABLE;
     obj = entry->ptr;
     if (!obj->ops->close_handle( obj, process, handle )) return STATUS_HANDLE_NOT_CLOSABLE;
+    trace_handle( "closed", process, handle, obj );
 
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
