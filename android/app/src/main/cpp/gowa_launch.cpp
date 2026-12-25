/* gowa-android: see gowa_launch.h. */
#include "gowa_launch.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__ANDROID__)
#include <android/log.h>
#define GOWA_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "gowa", __VA_ARGS__)
#else
#define GOWA_LOGI(...) (fprintf(stderr, "[gowa] " __VA_ARGS__), fputc('\n', stderr))
#endif

namespace {

typedef int (*boot_main_fn)(int, char**);

struct boot_call {
    boot_main_fn fn;
    int argc;
    char** argv;
    int result;
};

void* boot_thread(void* p)
{
    boot_call* c = static_cast<boot_call*>(p);
    c->result = c->fn(c->argc, c->argv);
    fflush(stdout);
    fflush(stderr);
    return nullptr;
}

/* The PPU main thread runs the title's own main on this host thread, with
 * guest-heavy host frames below it (lifted code recurses as the guest
 * calls); the 1 MB a Java or default pthread gets on Android is far too
 * little. Desktop builds of the harness run it on the process main thread,
 * which has 8 MB; give it more than that. */
constexpr size_t kBootStack = 64u << 20;

void redirect_output(const char* log_path)
{
    if (!log_path || !*log_path) return;
    const int fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) { GOWA_LOGI("cannot open log %s", log_path); return; }
    fflush(stdout);
    fflush(stderr);
    dup2(fd, STDOUT_FILENO);
    dup2(fd, STDERR_FILENO);
    close(fd);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    setvbuf(stderr, nullptr, _IOLBF, 0);
}

gowa_loaded_fn g_on_loaded = nullptr;

}  // namespace

extern "C" void gowa_set_on_loaded(gowa_loaded_fn fn) { g_on_loaded = fn; }

extern "C" int gowa_run_library(const char* library, int argc, char** argv,
                                const char* const* env, const char* log_path,
                                const char* work_dir)
{
    redirect_output(log_path);
    if (env)
        for (const char* const* e = env; *e; e++) {
            const char* eq = strchr(*e, '=');
            if (!eq || eq == *e) continue;
            char key[256];
            const size_t n = (size_t)(eq - *e) < sizeof key - 1 ? (size_t)(eq - *e) : sizeof key - 1;
            memcpy(key, *e, n);
            key[n] = 0;
            setenv(key, eq + 1, 1);
        }
    if (work_dir && *work_dir && chdir(work_dir) != 0)
        fprintf(stderr, "[gowa] chdir %s failed\n", work_dir);

    fprintf(stderr, "[gowa] loading %s\n", library);
    void* h = dlopen(library, RTLD_NOW | RTLD_GLOBAL);
    if (!h) {
        fprintf(stderr, "[gowa] dlopen %s: %s\n", library, dlerror());
        return -1;
    }
    boot_call call{};
    call.fn = reinterpret_cast<boot_main_fn>(dlsym(h, "gowa_boot_main"));
    if (!call.fn) {
        fprintf(stderr, "[gowa] %s has no gowa_boot_main: %s\n", library, dlerror());
        return -2;
    }
    if (g_on_loaded) g_on_loaded(h);
    call.argc = argc;
    call.argv = argv;
    call.result = -100;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, kBootStack);
    pthread_t t;
    const int rc = pthread_create(&t, &attr, boot_thread, &call);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        fprintf(stderr, "[gowa] pthread_create failed (%d)\n", rc);
        return -3;
    }
    pthread_join(t, nullptr);
    fprintf(stderr, "[gowa] gowa_boot_main returned %d\n", call.result);
    return call.result;
}
