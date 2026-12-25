/*
 * gowa-android: spu_fnrec.h on hosts other than Windows.
 *
 * spu_fnrec.c is the port's SPU function recorder and replayer, a lab tool
 * written against Win32 (SEH, FindFirstFile, thread suspension), so it is
 * built on Windows only. This file gives every other host the same public
 * API with the parts the GAME needs:
 *
 *   - native SPU functions register themselves (SPU_NATIVE_REGISTER) and a
 *     wrapped call runs the native one when there is one, unless SPU_NATIVE=0;
 *   - the GPU-EDGE hook (g_gpu_edge_hook, host/spu/edge_nocull.c) still sees
 *     image 218's wrapped calls;
 *   - recording and replay (SPU_FN_RECORD, SPU_FN_REPLAY) are not available:
 *     spu_fnrec_replay_main says so and fails.
 *
 * SPU_NATIVE here is only on/off ("0" = lifted everywhere). The Windows tool
 * also takes a list of functions; with no natives in the public tree that has
 * nothing to select yet.
 */
#if !defined(_WIN32)

#include "spu_fnrec.h"
#include "spu_iojrn.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>

/* The guest-I/O journal hooks live with the recorder (spu_fnrec.c defines
 * them on Windows); the runtime only reads them. */
__thread const spu_iojrn_ops* t_spu_iojrn;
const spu_iojrn_rt* g_spu_iojrn_rt;

/* Hooks other files install (host/spu/edge_nocull.c, private GPU builds). */
void* (*g_gpu_shadow_begin)(int stage, const void* gpr, const unsigned char* ls);
void (*g_gpu_shadow_end)(void* tok, const void* gpr, const unsigned char* ls);
void (*g_gpu_edge_hook)(spu_fn_desc* d, spu_context* ctx, int m, void (*run)(spu_fn_desc*, spu_context*, int));
volatile long long g_spu_skip_calls;

/* ---- native registry ---------------------------------------------------- */
static struct { int image; uint32_t addr; spu_fn_t fn; } s_natives[512];
static int s_nnatives;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;

void spu_native_register(int image, uint32_t addr, spu_fn_t fn)
{
    pthread_mutex_lock(&s_lock);
    if (s_nnatives < 512) {
        s_natives[s_nnatives].image = image;
        s_natives[s_nnatives].addr = addr;
        s_natives[s_nnatives].fn = fn;
        s_nnatives++;
    }
    pthread_mutex_unlock(&s_lock);
}

spu_fn_t spu_fn_native_for(int image, uint32_t addr)
{
    spu_fn_t fn = NULL;
    pthread_mutex_lock(&s_lock);
    for (int i = 0; i < s_nnatives; i++)
        if (s_natives[i].image == image && s_natives[i].addr == addr) { fn = s_natives[i].fn; break; }
    pthread_mutex_unlock(&s_lock);
    return fn;
}

/* ---- image notes ---------------------------------------------------------- */
static struct { int image; int mode; uint64_t hash; } s_imgs[64];
static int s_nimgs;

void spu_fnrec_note_image(int image, const char* src_hash, int float_mode)
{
    pthread_mutex_lock(&s_lock);
    int known = 0;
    for (int i = 0; i < s_nimgs; i++) if (s_imgs[i].image == image) known = 1;
    if (!known && s_nimgs < 64) {
        s_imgs[s_nimgs].image = image;
        s_imgs[s_nimgs].mode = float_mode;
        s_imgs[s_nimgs].hash = src_hash ? strtoull(src_hash, 0, 16) : 0;
        s_nimgs++;
    }
    pthread_mutex_unlock(&s_lock);
}

uint64_t spu_fnrec_image_hash(int image)
{
    uint64_t h = 0;
    pthread_mutex_lock(&s_lock);
    for (int i = 0; i < s_nimgs; i++) if (s_imgs[i].image == image) { h = s_imgs[i].hash; break; }
    pthread_mutex_unlock(&s_lock);
    return h;
}

/* ---- dispatch --------------------------------------------------------------- */
static int natives_allowed(void)
{
    static int s_on = -1;
    if (s_on < 0) { const char* e = getenv("SPU_NATIVE"); s_on = !(e && e[0] == '0' && e[1] == 0); }
    return s_on;
}

/* m: 0 lifted, 2 native (1, record, does not exist here). */
static void fn_exec(spu_fn_desc* d, spu_context* ctx, int m)
{
    if (m == 2 && d->native) d->native(ctx);
    else d->lifted(ctx);
}

void spu_fn_dispatch(spu_fn_desc* d, spu_context* ctx)
{
    int m = d->mode;
    if (m < 0) {
        if (!d->native) d->native = spu_fn_native_for(d->image, d->addr);
        m = (d->native && natives_allowed()) ? 2 : 0;
        d->mode = m;   /* benign race: every thread decides the same */
    }
    if (__builtin_expect(g_gpu_edge_hook != 0, 0) && d->image == 218) {
        g_gpu_edge_hook(d, ctx, m, fn_exec);
        return;
    }
    fn_exec(d, ctx, m);
}

/* No recording, no replay, no whole-job drain: see the top of the file. */
int spu_fnrec_job_drain(void)     { return 0; }
int spu_fnrec_job_watched(void)   { return 0; }
int spu_fnrec_replay_native(void) { return 0; }

/* -1: no replay asked for (SPU_FN_REPLAY unset), boot the game as usual. */
int spu_fnrec_replay_main(void)
{
    const char* dir = getenv("SPU_FN_REPLAY");
    if (!dir || !*dir) return -1;
    fprintf(stderr, "[fnrec] SPU function replay (SPU_FN_REPLAY) is Windows-only "
                    "(host/spu/spu_fnrec.c); nothing replayed.\n");
    return 1;
}

#endif /* !_WIN32 */
