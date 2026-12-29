--- dlls/ntdll/unix/server.c.orig	2026-12-13 22:41:15 UTC
+++ dlls/ntdll/unix/server.c
@@ -1523,6 +1523,24 @@ static int server_connect(void)
 }
 
 
+/***********************************************************************
+ *           server_accepted_connection
+ *
+ * Wait for the first message on a new connection to the server socket.
+ * A server that is exiting closes its socket without accepting the
+ * connections that are still queued on it, and those are reset.
+ */
+static BOOL server_accepted_connection( int fd )
+{
+    char dummy;
+    ssize_t ret;
+
+    while ((ret = recv( fd, &dummy, 1, MSG_PEEK )) == -1 && errno == EINTR);
+    if (!ret) return FALSE;
+    return ret > 0 || errno != ECONNRESET;
+}
+
+
 #ifdef __APPLE__
 #include <mach/mach.h>
 #include <mach/mach_error.h>
@@ -1581,10 +1599,10 @@ static int get_unix_tid(void)
 static int get_unix_tid(void)
 {
     int ret = -1;
-#ifdef HAVE_PTHREAD_GETTHREADID_NP
-    ret = pthread_getthreadid_np();
-#elif defined(linux)
+#if defined(linux)
     ret = syscall( __NR_gettid );
+#elif defined(HAVE_PTHREAD_GETTHREADID_NP)
+    ret = pthread_getthreadid_np();
 #elif defined(__sun)
     ret = pthread_self();
 #elif defined(__APPLE__)
@@ -1628,6 +1646,48 @@ static int init_thread_pipe(void)
 
 
 /***********************************************************************
+ *           create_eac_wine_pid / delete_eac_wine_pid
+ *
+ * Easy Anti-Cheat's launcher (start_protected_game.exe) waits for
+ * /tmp/eac_wine_pid_<unix pid in hex> holding the game's Wine process id
+ * (a raw DWORD) before it finishes setting up the anti-cheat client for
+ * the game; without it EOS reports "Anti-cheat client not available" and
+ * the launcher gives up waiting (EAC error 60101 elsewhere).  Wine builds
+ * that run EAC games write it when the process connects to wineserver
+ * (same as starcitizen-lug/patches wine/eac_60101_timeout.patch; PLAN 79).
+ * Written when EAC_LAUNCHERDIR is set, or, on FreeBSD, in EAC's re-exec'd
+ * game (the EAC libc stand-in is in LD_PRELOAD).  Removed at exit.
+ */
+static char eac_wine_pid[32];
+
+void delete_eac_wine_pid(void)
+{
+    if (!eac_wine_pid[0]) return;
+    unlink( eac_wine_pid );
+    eac_wine_pid[0] = 0;
+}
+
+static void create_eac_wine_pid( DWORD wine_pid )
+{
+    const char *preload = getenv( "LD_PRELOAD" );
+    int fd;
+
+    if (!getenv( "EAC_LAUNCHERDIR" ) && !(preload && strstr( preload, "/eac-glibc/libc.so.6" ))) return;
+    if (snprintf( eac_wine_pid, sizeof(eac_wine_pid), "/tmp/eac_wine_pid_%X", (unsigned int)getpid() ) <= 0) return;
+    if ((fd = open( eac_wine_pid, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0644 )) == -1)
+    {
+        WARN( "could not create %s: %s\n", eac_wine_pid, strerror( errno ) );
+        eac_wine_pid[0] = 0;
+        return;
+    }
+    if (write( fd, &wine_pid, sizeof(wine_pid) ) != sizeof(wine_pid)) WARN( "short write to %s\n", eac_wine_pid );
+    close( fd );
+    atexit( delete_eac_wine_pid );
+    TRACE( "wrote %s (wine pid %04x)\n", eac_wine_pid, (int)wine_pid );
+}
+
+
+/***********************************************************************
  *           process_exit_wrapper
  *
  * Close server socket and exit process normally.
@@ -1635,6 +1695,27 @@ void process_exit_wrapper( int status )
 void process_exit_wrapper( int status )
 {
     close( fd_socket );
+#ifdef __FreeBSD__
+    {
+        /* PLAN 107: in EAC's game (the EAC libc stand-in is preloaded) leave
+         * with _exit().  EAC's in-game module patches rtld's r_debug_state
+         * with a jmp to a trampoline page of its own; by the time the
+         * process exits that page is gone, and FreeBSD's rtld still calls
+         * r_debug_state while it finalizes/unloads objects (glibc does not
+         * at exit), so the last thread executes freed memory: an access
+         * violation at exit (NIGHTREIGN _61: fault at the jmp's target,
+         * EAC launcher exit code c0000005) or a frozen black window.  All
+         * Windows-side shutdown has run by now; only library finalizers
+         * are skipped.  Stdio is flushed and EAC's hand-off file removed. */
+        const char *preload = getenv( "LD_PRELOAD" );
+        if (preload && strstr( preload, "/eac-glibc/libc.so.6" ))
+        {
+            fflush( NULL );
+            delete_eac_wine_pid();
+            _exit( status );
+        }
+    }
+#endif
     exit( status );
 }
 
@@ -1674,7 +1755,13 @@ size_t server_init_process(void)
         if (arch && strcmp( arch, "win32" ) && strcmp( arch, "win64" ) && strcmp( arch, "wow64" ))
             fatal_error( "WINEARCH set to invalid value '%s', it must be win32, win64, or wow64.\n", arch );
 
-        fd_socket = server_connect();
+        for (i = 0; ; i++)
+        {
+            fd_socket = server_connect();
+            /* the server exited without accepting us, the next connection starts a new one */
+            if (server_accepted_connection( fd_socket ) || i == 5) break;
+            close( fd_socket );
+        }
     }
 
     /* setup the signal mask */
@@ -1783,6 +1870,7 @@ size_t server_init_process(void)
     }
 
     set_thread_id( NtCurrentTeb(), pid, tid );
+    create_eac_wine_pid( pid );   /* EAC launcher hand-off (PLAN 79) */
 
     for (i = 0; i < supported_machines_count; i++)
         if (supported_machines[i] == current_machine) return info_size;
