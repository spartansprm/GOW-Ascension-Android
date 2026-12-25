/*
 * gowa-android: the Vulkan backend presenting into a host-owned window
 * (ps3emu/host_video.h), the path the Android app's SurfaceView takes.
 *
 * Windows here are fake handles; their surfaces come from
 * VK_EXT_headless_surface (Mesa's lavapipe has it), so it runs on a GPU-less
 * CI runner. Checks:
 *   - frames reach the window only while one is attached
 *   - detaching waits for the renderer and then the handle is released
 *   - a detach the renderer does not answer in time returns -1, and the
 *     handle is released once the renderer catches up
 *   - the same window set twice (a resize) is two references, both released
 *   - every reference handed over is released exactly once
 * Exit 77 (CTest's skip) when there is no Vulkan device with headless
 * surfaces.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "rsx_vulkan_backend.h"
#include "ps3emu/host_video.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define W1 ((void*)(uintptr_t)0x1001)
#define W2 ((void*)(uintptr_t)0x1002)
#define W3 ((void*)(uintptr_t)0x1003)

/* Guest memory base: every harness defines it (host_posix.c does the same);
 * nothing here reads guest memory. */
uint8_t* vm_base = NULL;

static int s_released[4];
static int s_fail;

#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); s_fail = 1; } } while (0)

static int make_surface(void* instance, void* gipa, void* window, void* user, uint64_t* out)
{
    (void)window; (void)user;
    PFN_vkGetInstanceProcAddr gpa = (PFN_vkGetInstanceProcAddr)gipa;
    PFN_vkCreateHeadlessSurfaceEXT create =
        (PFN_vkCreateHeadlessSurfaceEXT)gpa((VkInstance)instance, "vkCreateHeadlessSurfaceEXT");
    if (!create) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkHeadlessSurfaceCreateInfoEXT ci = { .sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT };
    VkSurfaceKHR s = VK_NULL_HANDLE;
    VkResult r = create((VkInstance)instance, &ci, NULL, &s);
    *out = (uint64_t)s;
    return (int)r;
}

static void release_window(void* window, void* user)
{
    (void)user;
    uintptr_t i = (uintptr_t)window - 0x1000;
    if (i >= 1 && i <= 3) s_released[i]++;
    else { printf("FAIL: released unknown window %p\n", window); s_fail = 1; }
}

/* set_window on another thread, as the app's UI thread does, while the
 * renderer (this thread) keeps presenting until it returns. */
typedef struct { void* win; uint32_t w, h, timeout; volatile int done; int rc; } setter;
static void* setter_main(void* p)
{
    setter* s = (setter*)p;
    s->rc = ps3_video_host_set_window(s->win, s->w, s->h, s->timeout);
    __atomic_store_n(&s->done, 1, __ATOMIC_RELEASE);
    return NULL;
}
static int set_while_presenting(void* win, uint32_t w, uint32_t h, uint32_t timeout, int present)
{
    setter s = { win, w, h, timeout, 0, 0 };
    pthread_t t;
    pthread_create(&t, NULL, setter_main, &s);
    while (!__atomic_load_n(&s.done, __ATOMIC_ACQUIRE)) {
        if (present) rsx_vulkan_backend_present();
        usleep(1000);
    }
    pthread_join(t, NULL);
    return s.rc;
}

int main(void)
{
    const char* exts[] = { "VK_KHR_surface", "VK_EXT_headless_surface" };
    ps3_video_host_set_platform(exts, 2, make_surface, release_window, NULL);

    /* A window attached before the renderer exists. */
    CHECK(ps3_video_host_set_window(W1, 640, 360, 1000) == 0, "attach before init");
    if (rsx_vulkan_backend_init(320, 180, "test_vk_host_window") != 0) {
        printf("SKIP: no Vulkan device with VK_EXT_headless_surface\n");
        return 77;
    }
    uint32_t f0 = ps3_video_host_frames();
    for (int i = 0; i < 3; i++) rsx_vulkan_backend_present();
    CHECK(ps3_video_host_frames() == f0 + 3, "3 frames to W1, got %u", ps3_video_host_frames() - f0);

    /* Detach: waits for the renderer, then W1 is released. */
    CHECK(set_while_presenting(NULL, 0, 0, 2000, 1) == 0, "detach W1");
    CHECK(s_released[1] == 1, "W1 released once, got %d", s_released[1]);
    f0 = ps3_video_host_frames();
    for (int i = 0; i < 3; i++) rsx_vulkan_backend_present();
    CHECK(ps3_video_host_frames() == f0, "no frames without a window");

    /* Attach W2, then a resize: the same window again. */
    CHECK(ps3_video_host_set_window(W2, 800, 600, 1000) == 0, "attach W2");
    rsx_vulkan_backend_present();
    CHECK(set_while_presenting(W2, 1024, 768, 2000, 1) == 0, "resize W2");
    CHECK(s_released[2] == 1, "first W2 reference released, got %d", s_released[2]);
    f0 = ps3_video_host_frames();
    rsx_vulkan_backend_present();
    CHECK(ps3_video_host_frames() == f0 + 1, "a frame to the resized W2");

    /* A renderer that does not present: the detach times out, the window
     * stays referenced, and is released once the renderer catches up. */
    CHECK(set_while_presenting(W3, 640, 480, 2000, 1) == 0, "attach W3");
    CHECK(s_released[2] == 2, "second W2 reference released, got %d", s_released[2]);
    CHECK(set_while_presenting(NULL, 0, 0, 100, 0) == -1, "detach without the renderer times out");
    CHECK(s_released[3] == 0, "W3 still held by the renderer");
    rsx_vulkan_backend_pump_messages();
    CHECK(s_released[3] == 1, "W3 released after the renderer caught up, got %d", s_released[3]);

    /* Shutdown with a window attached: it stays the host's until replaced. */
    CHECK(ps3_video_host_set_window(W1, 640, 360, 1000) == 0, "attach W1 again");
    rsx_vulkan_backend_present();
    rsx_vulkan_backend_shutdown();
    CHECK(s_released[1] == 1, "W1 not released by shutdown (the host still has it set)");
    CHECK(ps3_video_host_set_window(NULL, 0, 0, 1000) == 0, "detach after shutdown");
    CHECK(s_released[1] == 2 && s_released[2] == 2 && s_released[3] == 1,
          "every reference released once: %d %d %d", s_released[1], s_released[2], s_released[3]);

    printf(s_fail ? "test_vk_host_window: FAILED\n" : "test_vk_host_window: OK\n");
    return s_fail;
}
