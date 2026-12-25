/*
 * gowa-android: a window the host owns, for the RSX renderer to present into
 *
 * The Vulkan backend opens its own SDL2 window on desktop Linux. On Android
 * the window belongs to the app (a SurfaceView's ANativeWindow), comes and
 * goes with the activity, and is created on the UI thread, not the renderer's.
 * This module is the hand-off between the two:
 *
 *   host side (any thread):
 *     ps3_video_host_set_platform()  once, before the renderer starts: the
 *         Vulkan instance extensions a surface needs, how to make a
 *         VkSurfaceKHR from a window, how to release a window reference.
 *     ps3_video_host_set_window()    whenever the window appears, changes size
 *         or goes away (NULL). Takes one reference to the window; the module
 *         releases it (release callback) once nothing uses it any more.
 *
 *   renderer side (its own thread, from its present):
 *     ps3_video_host_renderer_begin / _end, _poll, _done -- see below.
 *
 * Detaching (window = NULL, or a new window) waits, up to timeout_ms, for the
 * renderer to stop using the old window, which is what Android's
 * surfaceDestroyed() requires. If the renderer does not present in that time
 * (a stalled title), the call returns anyway: the renderer still holds its
 * reference, so the window object stays valid and presents to it fail
 * cleanly until it is dropped.
 *
 * Plain C, no Vulkan types: handles travel as void* / uint64_t.
 */
#ifndef PS3EMU_HOST_VIDEO_H
#define PS3EMU_HOST_VIDEO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Make a VkSurfaceKHR for window on instance. get_instance_proc_addr is the
 * renderer's PFN_vkGetInstanceProcAddr. Returns a VkResult (0 = VK_SUCCESS). */
typedef int  (*ps3_video_host_surface_fn)(void* instance, void* get_instance_proc_addr,
                                           void* window, void* user, uint64_t* surface);
/* Drop the reference set_window() handed over. May be NULL. */
typedef void (*ps3_video_host_release_fn)(void* window, void* user);

#define PS3_VIDEO_HOST_MAX_EXTS 4

/* exts: the instance extensions (VK_KHR_surface + the platform's), copied. */
void ps3_video_host_set_platform(const char* const* exts, uint32_t ext_count,
                                 ps3_video_host_surface_fn make_surface,
                                 ps3_video_host_release_fn release, void* user);

/* Attach window (width x height pixels), or detach with window = NULL.
 * Returns 0 once the renderer has let go of the previous window (or there was
 * no renderer / no previous window), -1 if timeout_ms passed first. */
int  ps3_video_host_set_window(void* window, uint32_t width, uint32_t height,
                               uint32_t timeout_ms);

/* Frames the renderer has put on a host window so far. */
uint32_t ps3_video_host_frames(void);

/* ---- renderer side ---------------------------------------------------- */

/* Is a platform set? Fills its extension list (exts must hold
 * PS3_VIDEO_HOST_MAX_EXTS). Returns the count, 0 = no host window support. */
uint32_t ps3_video_host_platform_exts(const char** exts);

/* Make a surface through the platform callback. */
int  ps3_video_host_make_surface(void* instance, void* gipa, void* window, uint64_t* surface);

/* The renderer is up (it may consume windows) / gone (it holds none). */
void ps3_video_host_renderer_begin(void);
void ps3_video_host_renderer_end(void);

/* Has the window changed since generation *gen? If so returns 1 and fills
 * *gen, *window (NULL = none), *width, *height. */
int  ps3_video_host_poll(uint64_t* gen, void** window, uint32_t* width, uint32_t* height);

/* The renderer now uses (only) the window of generation gen: every older one
 * it held is released. */
void ps3_video_host_done(uint64_t gen);

/* One frame went to the host window. */
void ps3_video_host_frame_presented(void);

#ifdef __cplusplus
}
#endif

#endif /* PS3EMU_HOST_VIDEO_H */
