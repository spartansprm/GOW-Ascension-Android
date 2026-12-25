/*
 * gowa-android: run a recompiled title that was built as a shared library
 * (libgowa.so, the game; libps3smoke.so, the runtime self-test), both of
 * which export boot_main.cpp's main() as gowa_boot_main.
 *
 * No JNI in here, so the same code is exercised on a desktop arm64 host under
 * qemu (tools/gowa_launch_test.cpp) as in the app.
 */
#ifndef GOWA_LAUNCH_H
#define GOWA_LAUNCH_H

#ifdef __cplusplus
extern "C" {
#endif

/* Load `library` (a bare soname such as "libgowa.so" is searched where the
 * app's own libraries are), point stdout and stderr at `log_path` (appended,
 * line-buffered; NULL keeps them), chdir to `work_dir` (NULL: stay), set each
 * "KEY=VALUE" of `env` (NULL-terminated, may be NULL), and call
 * gowa_boot_main(argc, argv) on a thread with a large stack.
 *
 * Returns gowa_boot_main's result, or a negative launcher error:
 *   -1 dlopen failed, -2 no gowa_boot_main in it, -3 thread creation failed.
 * The title may also end the process itself (sys_process_exit -> exit). */
int gowa_run_library(const char* library, int argc, char** argv,
                     const char* const* env, const char* log_path,
                     const char* work_dir);

/* Called with the dlopen handle once the library is loaded, before
 * gowa_boot_main starts: where the app hands the runtime its window
 * platform (ps3emu/host_video.h), which lives inside that library. */
typedef void (*gowa_loaded_fn)(void* handle);
void gowa_set_on_loaded(gowa_loaded_fn fn);

#ifdef __cplusplus
}
#endif

#endif /* GOWA_LAUNCH_H */
