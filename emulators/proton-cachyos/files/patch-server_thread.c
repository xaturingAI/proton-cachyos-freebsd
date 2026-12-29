--- server/thread.c.orig	2026-12-13 22:41:15 UTC
+++ server/thread.c
@@ -390,6 +390,57 @@ static void apply_thread_priority( struct thread *thre
     mach_port_deallocate( mach_task_self(), thread_port );
 }
 
+#elif defined(__FreeBSD__)
+#include <sys/rtprio.h>
+
+/*
+ * FreeBSD: time-critical and realtime-class Windows threads (audio mixers,
+ * XAudio2/FAudio, MMCSS "Pro Audio") get a realtime rtprio, so they are not
+ * starved by the game's busy threads (audio crackle under load).  Allowed
+ * for root, or for members of group "realtime" when mac_priority(4) is
+ * loaded; tested once at startup.  Normal-band threads stay timeshare (the
+ * Linux path above only changes niceness, which FreeBSD cannot do per
+ * thread).  WINE_FREEBSD_RTPRIO=0 turns it off.  Not for upstream as is.
+ */
+static int rt_allowed;
+
+void init_threading(void)
+{
+    struct rtprio rt = { RTP_PRIO_REALTIME, RTP_PRIO_MAX }, normal = { RTP_PRIO_NORMAL, 0 };
+    const char *env = getenv( "WINE_FREEBSD_RTPRIO" );
+
+    if (env && !strcmp( env, "0" )) return;
+    /* try it on ourselves (lowest realtime level), then go back to timeshare */
+    if (!rtprio_thread( RTP_SET, 0, &rt ))
+    {
+        rt_allowed = 1;
+        rtprio_thread( RTP_SET, 0, &normal );
+    }
+    if (debug_level) fprintf( stderr, "wine: realtime priority for time-critical threads %s\n",
+                              rt_allowed ? "enabled (rtprio)" : "not allowed (needs group realtime + mac_priority)" );
+}
+
+static void apply_thread_priority( struct thread *thread )
+{
+    int effective_priority = get_effective_thread_priority( thread );
+    struct rtprio rtp;
+
+    if (!rt_allowed) return;
+    if (effective_priority >= THREAD_BASE_PRIORITY_LOWRT)   /* 15: TIME_CRITICAL, or realtime class */
+    {
+        /* NT 15..31 -> rtprio 31 (lowest realtime) .. 15; 0-14 stay free
+         * for the system's own realtime threads */
+        rtp.type = RTP_PRIO_REALTIME;
+        rtp.prio = RTP_PRIO_MAX - min( effective_priority - THREAD_BASE_PRIORITY_LOWRT, 16 );
+    }
+    else
+    {
+        rtp.type = RTP_PRIO_NORMAL;
+        rtp.prio = 0;
+    }
+    rtprio_thread( RTP_SET, thread->unix_tid, &rtp );
+}
+
 #else
 
 void init_threading(void)
