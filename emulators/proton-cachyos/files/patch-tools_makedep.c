--- tools/makedep.c.orig	2026-12-13 22:41:15 UTC
+++ tools/makedep.c
@@ -3460,7 +3460,7 @@ static void output_source_one_arch( struct makefile *m
     obj2[ sizeof( obj2 ) - 1] = '\0';
     replace_char( obj2, '-', '_' );
     replace_char( obj2, '.', '_' );
-    output_filename( arch_make_variable( strmake( "%s_CFLAGS", basename( obj2 ) ), arch ));
+    output_filename( arch_make_variable( strmake( "%s_CFLAGS", get_basename( obj2 ) ), arch ));
     output( "\n" );
 
     if (make->testdll && strendswith( source->name, ".c" ) &&
@@ -3933,7 +3933,7 @@ static void output_programs( struct makefile *make )
         strncpy( program2, program, sizeof( program2 ) );
         program2[ sizeof( program2 ) - 1] = '\0';
         replace_char( program2, '-', '_' );
-        output_filename( arch_make_variable( strmake( "%s_LDFLAGS", basename( program2 ) ), arch ));
+        output_filename( arch_make_variable( strmake( "%s_LDFLAGS", get_basename( program2 ) ), arch ));
         output( "\n" );
         strarray_add( &make->all_targets[arch], program );
 
@@ -3998,6 +3998,8 @@ static void output_subdirs( struct makefile *make )
 
         strarray_addall_path( &all_targets, submakes[i]->obj_dir, submakes[i]->font_files );
         if (!strcmp( submakes[i]->obj_dir, "tools" ) || !strncmp( submakes[i]->obj_dir, "tools/", 6 ))
+            strarray_add( &tooldeps_deps, obj_dir_path( submakes[i], "all" ));
+        if (!strcmp( submakes[i]->obj_dir, "nls" ) || !strncmp( submakes[i]->obj_dir, "nls/", 4 ))
             strarray_add( &tooldeps_deps, obj_dir_path( submakes[i], "all" ));
         if (submakes[i]->testdll)
             strarray_add( &buildtest_deps, obj_dir_path( submakes[i], "all" ));
