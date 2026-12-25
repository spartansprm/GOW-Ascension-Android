/*
 * gowa-android: the JNI side of RuntimeService and GameActivity (both run in
 * the ":runtime" process, so a title that ends the process does not take the
 * UI with it).
 *
 * The window: GameActivity's SurfaceView hands its Surface over as an
 * ANativeWindow. The renderer that presents into it lives inside the title's
 * library (the runtime is linked into libgowa.so / libps3host.so), so its
 * ps3emu/host_video.h entry points are found with dlsym once the launcher has
 * loaded it; a window that arrives earlier waits here until then.
 */
#include <jni.h>
#include <dlfcn.h>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include <android/log.h>
#include <android/native_window_jni.h>

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>

#include "gowa_launch.h"

#define GOWA_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "gowa", __VA_ARGS__)

namespace {

std::string to_string(JNIEnv* env, jstring s)
{
    if (!s) return std::string();
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string r(c ? c : "");
    if (c) env->ReleaseStringUTFChars(s, c);
    return r;
}

std::vector<std::string> to_strings(JNIEnv* env, jobjectArray a)
{
    std::vector<std::string> r;
    if (!a) return r;
    const jsize n = env->GetArrayLength(a);
    for (jsize i = 0; i < n; i++) {
        jstring s = static_cast<jstring>(env->GetObjectArrayElement(a, i));
        r.push_back(to_string(env, s));
        env->DeleteLocalRef(s);
    }
    return r;
}

/* ---- the window hand-off (ps3emu/host_video.h, resolved by dlsym) ---- */
typedef int  (*surface_fn)(void*, void*, void*, void*, uint64_t*);
typedef void (*release_fn)(void*, void*);
typedef void (*set_platform_fn)(const char* const*, uint32_t, surface_fn, release_fn, void*);
typedef int  (*set_window_fn)(void*, uint32_t, uint32_t, uint32_t);
typedef uint32_t (*frames_fn)(void);

std::mutex     g_mu;
set_window_fn  g_set_window = nullptr;
frames_fn      g_frames = nullptr;
ANativeWindow* g_pending = nullptr;   /* set before the library was loaded */
uint32_t       g_pending_w = 0, g_pending_h = 0;

/* How long surfaceDestroyed() waits for the renderer to let go. */
constexpr uint32_t kDetachTimeoutMs = 2000;

int make_android_surface(void* instance, void* gipa, void* window, void*, uint64_t* out)
{
    auto gpa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(gipa);
    auto create = reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(
        gpa(static_cast<VkInstance>(instance), "vkCreateAndroidSurfaceKHR"));
    if (!create) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkAndroidSurfaceCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
    ci.window = static_cast<ANativeWindow*>(window);
    VkSurfaceKHR s = VK_NULL_HANDLE;
    const VkResult r = create(static_cast<VkInstance>(instance), &ci, nullptr, &s);
    *out = reinterpret_cast<uint64_t>(s);
    return static_cast<int>(r);
}

void release_android_window(void* window, void*)
{
    ANativeWindow_release(static_cast<ANativeWindow*>(window));
}

void on_library_loaded(void* handle)
{
    auto set_platform = reinterpret_cast<set_platform_fn>(dlsym(handle, "ps3_video_host_set_platform"));
    auto set_window = reinterpret_cast<set_window_fn>(dlsym(handle, "ps3_video_host_set_window"));
    auto frames = reinterpret_cast<frames_fn>(dlsym(handle, "ps3_video_host_frames"));
    if (!set_platform || !set_window) {
        fprintf(stderr, "[gowa] the title has no host window support; running without a picture\n");
        return;
    }
    static const char* const kExts[] = { "VK_KHR_surface", "VK_KHR_android_surface" };
    set_platform(kExts, 2, make_android_surface, release_android_window, nullptr);
    std::lock_guard<std::mutex> lock(g_mu);
    g_set_window = set_window;
    g_frames = frames;
    if (g_pending) {
        set_window(g_pending, g_pending_w, g_pending_h, 0);   /* no renderer yet: no wait */
        g_pending = nullptr;
    }
}

int run_title(JNIEnv* env, jstring library, jobjectArray args, jobjectArray environment,
              jstring log_path, jstring work_dir);

}  // namespace

extern "C" JNIEXPORT jint JNICALL
Java_org_gowaport_android_RuntimeService_nativeRun(JNIEnv* env, jclass,
                                                   jstring library, jobjectArray args,
                                                   jobjectArray environment,
                                                   jstring log_path, jstring work_dir)
{
    return run_title(env, library, args, environment, log_path, work_dir);
}

extern "C" JNIEXPORT jint JNICALL
Java_org_gowaport_android_GameActivity_nativeRun(JNIEnv* env, jclass,
                                                 jstring library, jobjectArray args,
                                                 jobjectArray environment,
                                                 jstring log_path, jstring work_dir)
{
    gowa_set_on_loaded(on_library_loaded);
    return run_title(env, library, args, environment, log_path, work_dir);
}

/* surface = null detaches; returns once the renderer no longer uses the old
 * window (or the timeout passed), as surfaceDestroyed() requires. */
extern "C" JNIEXPORT void JNICALL
Java_org_gowaport_android_GameActivity_nativeSetWindow(JNIEnv* env, jclass, jobject surface,
                                                       jint width, jint height)
{
    ANativeWindow* win = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;  /* +1 ref */
    std::lock_guard<std::mutex> lock(g_mu);
    if (!g_set_window) {
        if (g_pending) ANativeWindow_release(g_pending);
        g_pending = win;
        g_pending_w = static_cast<uint32_t>(width);
        g_pending_h = static_cast<uint32_t>(height);
        return;
    }
    if (g_set_window(win, static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                     kDetachTimeoutMs) != 0)
        GOWA_LOGI("the renderer did not release the old window in %u ms", kDetachTimeoutMs);
}

extern "C" JNIEXPORT jint JNICALL
Java_org_gowaport_android_GameActivity_nativeFrames(JNIEnv*, jclass)
{
    std::lock_guard<std::mutex> lock(g_mu);
    return g_frames ? static_cast<jint>(g_frames()) : 0;
}

namespace {

int run_title(JNIEnv* env, jstring library, jobjectArray args, jobjectArray environment,
              jstring log_path, jstring work_dir)
{
    const std::string lib = to_string(env, library);
    const std::string log = to_string(env, log_path);
    const std::string cwd = to_string(env, work_dir);
    static std::vector<std::string> s_args;   /* argv outlives the call: the title keeps pointers */
    s_args = to_strings(env, args);
    const std::vector<std::string> kv = to_strings(env, environment);

    static std::vector<char*> s_argv;
    s_argv.clear();
    for (std::string& a : s_args) s_argv.push_back(a.data());
    s_argv.push_back(nullptr);

    std::vector<const char*> envp;
    for (const std::string& e : kv) envp.push_back(e.c_str());
    envp.push_back(nullptr);

    return gowa_run_library(lib.c_str(), static_cast<int>(s_args.size()), s_argv.data(),
                            envp.data(), log.empty() ? nullptr : log.c_str(),
                            cwd.empty() ? nullptr : cwd.c_str());
}

}  // namespace
