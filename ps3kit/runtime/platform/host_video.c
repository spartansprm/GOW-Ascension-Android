/*
 * gowa-android: host-owned window hand-off for the renderer. See
 * include/ps3emu/host_video.h.
 *
 * Every set_window() hands over one reference, and it belongs to that call's
 * generation (the same window set twice -- a resize -- is two references).
 * Three slots, each a generation and the reference it owns:
 *   cur    the window the host set last
 *   taken  the one the renderer picked up at its last poll
 *   used   the one the renderer has (or had) its surface on
 * Slots of the same generation share the one reference. A reference is
 * released when no slot holds its generation any more.
 */
#include "ps3emu/host_video.h"

#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <time.h>

static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_cv = PTHREAD_COND_INITIALIZER;

static char  s_ext_store[PS3_VIDEO_HOST_MAX_EXTS][64];
static const char* s_exts[PS3_VIDEO_HOST_MAX_EXTS];
static uint32_t s_ext_count;
static ps3_video_host_surface_fn s_make;
static ps3_video_host_release_fn s_release;
static void* s_user;

typedef struct { void* win; uint64_t gen; uint32_t w, h; } slot;
static slot     s_cur, s_taken, s_used;   /* gen 0 = empty            */
static uint64_t s_gen;          /* bumped by every set_window             */
static int      s_live;         /* a renderer is between begin and end    */
static volatile uint32_t s_frames;

static void release_locked(void* w)
{
    if (w && s_release) s_release(w, s_user);
}

/* Drop slot x's reference unless another slot still holds its generation. */
static void drop_slot(slot* x)
{
    if (x->gen && x->win) {
        int shared = (x != &s_cur   && s_cur.gen   == x->gen) ||
                     (x != &s_taken && s_taken.gen == x->gen) ||
                     (x != &s_used  && s_used.gen  == x->gen);
        if (!shared) release_locked(x->win);
    }
    memset(x, 0, sizeof *x);
}

/* The renderer still has something of a generation older than g. */
static int renderer_behind(uint64_t g)
{
    return s_live && ((s_used.win && s_used.gen < g) || (s_taken.win && s_taken.gen < g));
}

void ps3_video_host_set_platform(const char* const* exts, uint32_t ext_count,
                                 ps3_video_host_surface_fn make_surface,
                                 ps3_video_host_release_fn release, void* user)
{
    pthread_mutex_lock(&s_mu);
    if (ext_count > PS3_VIDEO_HOST_MAX_EXTS) ext_count = PS3_VIDEO_HOST_MAX_EXTS;
    for (uint32_t i = 0; i < ext_count; i++) {
        strncpy(s_ext_store[i], exts[i], sizeof s_ext_store[i] - 1);
        s_ext_store[i][sizeof s_ext_store[i] - 1] = 0;
        s_exts[i] = s_ext_store[i];
    }
    s_ext_count = ext_count;
    s_make = make_surface;
    s_release = release;
    s_user = user;
    pthread_mutex_unlock(&s_mu);
}

int ps3_video_host_set_window(void* window, uint32_t width, uint32_t height,
                              uint32_t timeout_ms)
{
    pthread_mutex_lock(&s_mu);
    drop_slot(&s_cur);            /* released only if the renderer never took it */
    const uint64_t g = ++s_gen;
    s_cur.win = window; s_cur.gen = g; s_cur.w = width; s_cur.h = height;
    pthread_cond_broadcast(&s_cv);

    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec  += timeout_ms / 1000u;
    until.tv_nsec += (long)(timeout_ms % 1000u) * 1000000L;
    if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
    int rc = 0;
    while (renderer_behind(g)) {
        if (pthread_cond_timedwait(&s_cv, &s_mu, &until) == ETIMEDOUT) { rc = -1; break; }
    }
    pthread_mutex_unlock(&s_mu);
    return rc;
}

uint32_t ps3_video_host_frames(void) { return __atomic_load_n(&s_frames, __ATOMIC_RELAXED); }

uint32_t ps3_video_host_platform_exts(const char** exts)
{
    pthread_mutex_lock(&s_mu);
    uint32_t n = s_make ? s_ext_count : 0;
    for (uint32_t i = 0; i < n; i++) exts[i] = s_exts[i];
    pthread_mutex_unlock(&s_mu);
    return n;
}

int ps3_video_host_make_surface(void* instance, void* gipa, void* window, uint64_t* surface)
{
    ps3_video_host_surface_fn f;
    void* u;
    pthread_mutex_lock(&s_mu);
    f = s_make; u = s_user;
    pthread_mutex_unlock(&s_mu);
    if (!f) return -1;
    return f(instance, gipa, window, u, surface);
}

void ps3_video_host_renderer_begin(void)
{
    pthread_mutex_lock(&s_mu);
    s_live = 1;
    pthread_mutex_unlock(&s_mu);
}

void ps3_video_host_renderer_end(void)
{
    pthread_mutex_lock(&s_mu);
    drop_slot(&s_taken);
    drop_slot(&s_used);
    s_live = 0;
    pthread_cond_broadcast(&s_cv);
    pthread_mutex_unlock(&s_mu);
}

int ps3_video_host_poll(uint64_t* gen, void** window, uint32_t* width, uint32_t* height)
{
    pthread_mutex_lock(&s_mu);
    int changed = s_cur.gen && *gen != s_cur.gen;
    if (changed) {
        if (s_taken.gen != s_used.gen) drop_slot(&s_taken);   /* taken, never done */
        s_taken = s_cur;
        *gen = s_cur.gen;
        *window = s_cur.win;
        *width = s_cur.w;
        *height = s_cur.h;
    }
    pthread_mutex_unlock(&s_mu);
    return changed;
}

void ps3_video_host_done(uint64_t gen)
{
    pthread_mutex_lock(&s_mu);
    if (gen == s_taken.gen && gen != s_used.gen) {
        drop_slot(&s_used);
        s_used = s_taken;
        pthread_cond_broadcast(&s_cv);
    }
    pthread_mutex_unlock(&s_mu);
}

void ps3_video_host_frame_presented(void)
{
    __atomic_fetch_add(&s_frames, 1u, __ATOMIC_RELAXED);
}
