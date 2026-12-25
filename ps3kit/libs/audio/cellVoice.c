/*
 * ps3recomp - cellVoice HLE implementation
 *
 * God of War: Ascension's headset chat (0x3F6C10 init, 0x3F661C reader,
 * 0x3F6A5C writer, 0x3F6F20 per-remote port) builds this graph:
 *
 *   IN_MIC (threshold 100)        -> OUT_VOICE (7300 bps)   read by the game's
 *                                    "voice thread" every 160 ms in <=128-byte
 *                                    chunks, queued (64 slots) and sent one
 *                                    chunk per outgoing state packet
 *   IN_VOICE (one per remote)     -> OUT_SECONDARY (headset) the game hands each
 *                                    received chunk to WriteToIPort
 *
 * Here: a host worker thread owns WASAPI (default microphone + default
 * speaker, shared mode, the device's own mix format, our own resampling).
 * Mic audio -> 100 Hz high-pass, low-pass, resample to the codec rate ->
 * push-to-talk / voice-activity gate -> voice_codec.h frames (<=128 B, each
 * self-contained) -> OUT_VOICE queue. ReadFromOPort hands out whole frames
 * only, so one game chunk = one frame. WriteToIPort decodes into a per-port
 * 16 kHz jitter buffer; the worker mixes every IN_VOICE port connected to a
 * live output and plays it. The game threads only do short locked copies.
 *
 * No microphone: everything still succeeds, OUT_VOICE simply stays empty
 * (status bit2). PS3_VOICE=0 turns the devices off completely.
 *
 * env: PS3_VOICE_MODE 0/1/2 (1), PS3_VOICE_VOLUME 0..200 (100),
 *      PS3_VOICE_CODEC 6k3 | 6k4 | 8k2 | 8k3 | 8k4 (6k3 = 6 kHz 3-bit,
 *      2.4 KB/s, 19 frames/s), PS3_VOICE_MIC_GAIN percent (100),
 *      PS3_VOICE_VAD_DB open-mic threshold in dBFS (-45), PS3_VOICE_LOG=1.
 */

#include "cellVoice.h"
#include "voice_codec.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include "../../runtime/ppu/ppu_memory.h"   /* vm_read*, vm_write*, vm_memcpy_*: guest EA <-> host */

/* runtime/syscalls/sys_event.c (forward-declared like cellAudio.c does) */
extern uint32_t sys_event_queue_create_direct(uint64_t key, int32_t size);

#if defined(_WIN32) && !defined(PS3_VOICE_TEST)
  #define VOICE_DEVICES 1
#else
  #define VOICE_DEVICES 0
#endif

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
  #include <process.h>
  static CRITICAL_SECTION s_lock;
  static volatile LONG    s_lock_state = 0;
  static void v_lock_init(void)
  {
      if (s_lock_state == 2) return;
      if (InterlockedCompareExchange(&s_lock_state, 1, 0) == 0) {
          InitializeCriticalSection(&s_lock);
          InterlockedExchange(&s_lock_state, 2);
      } else {
          while (s_lock_state != 2) Sleep(0);
      }
  }
  #define V_LOCK()   (v_lock_init(), EnterCriticalSection(&s_lock))
  #define V_UNLOCK() LeaveCriticalSection(&s_lock)
  static uint64_t v_now_ms(void) { return (uint64_t)GetTickCount64(); }
#else
  #include <pthread.h>
  #include <time.h>
  static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
  #define V_LOCK()   pthread_mutex_lock(&s_lock)
  #define V_UNLOCK() pthread_mutex_unlock(&s_lock)
  static uint64_t v_now_ms(void)
  {
      struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
      return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
  }
#endif

#if VOICE_DEVICES
  #include <mmdeviceapi.h>
  #include <audioclient.h>
  #include <audiopolicy.h>
  static const GUID v_IID_IAudioSessionControl  = {0xF4B1A599,0x7266,0x4319,{0xA8,0xCA,0xE7,0x0A,0xCB,0x11,0xE8,0xCD}};
  static const GUID v_IID_IAudioSessionControl2 = {0xBFB7FF88,0x7239,0x4FC9,{0x8F,0xA2,0x07,0xC9,0x50,0xBE,0x9C,0x6D}};
  static const GUID v_CLSID_MMDeviceEnumerator = {0xBCDE0395,0xE52F,0x467C,{0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E}};
  static const GUID v_IID_IMMDeviceEnumerator  = {0xA95664D2,0x9614,0x4F35,{0xA7,0x46,0xDE,0x8D,0xB6,0x36,0x17,0xE6}};
  static const GUID v_IID_IAudioClient         = {0x1CB9AD4C,0xDBFA,0x4C32,{0xB1,0x78,0xC2,0xF5,0x68,0xA7,0x03,0xB2}};
  static const GUID v_IID_IAudioRenderClient   = {0xF294ACFC,0x3146,0x4483,{0xA7,0xBF,0xAD,0xDC,0xA7,0xC2,0x60,0xE2}};
  static const GUID v_IID_IAudioCaptureClient  = {0xC8ADBD64,0xE71E,0x48A0,{0xA4,0xDE,0x18,0x5C,0x39,0x5C,0xD3,0x17}};
  static const GUID v_SUBTYPE_FLOAT            = {0x00000003,0x0000,0x0010,{0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71}};
#endif

/* ---------------------------------------------------------------------------
 * Small DSP helpers
 * -------------------------------------------------------------------------*/

#define MIX_RATE 16000            /* jitter buffers and the playback mix */

typedef struct { float b0, b1, b2, a1, a2, z1, z2; } v_bq;

static void bq_set(v_bq* f, double fs, double fc, int highpass)
{
    const double q = 0.7071;
    if (fc > fs * 0.45) fc = fs * 0.45;
    double w = 2.0 * 3.14159265358979 * fc / fs, c = cos(w), al = sin(w) / (2.0 * q);
    double a0 = 1.0 + al;
    double b0 = highpass ? (1.0 + c) / 2.0 : (1.0 - c) / 2.0;
    double b1 = highpass ? -(1.0 + c) : (1.0 - c);
    f->b0 = (float)(b0 / a0); f->b1 = (float)(b1 / a0); f->b2 = (float)(b0 / a0);
    f->a1 = (float)(-2.0 * c / a0); f->a2 = (float)((1.0 - al) / a0);
    f->z1 = f->z2 = 0.0f;
}

static inline float bq_run(v_bq* f, float x)
{
    float y = f->b0 * x + f->z1;
    f->z1 = f->b1 * x - f->a1 * y + f->z2;
    f->z2 = f->b2 * x - f->a2 * y;
    return y;
}

/* Streaming linear resampler: step = in_rate / out_rate. Consumes all n
 * inputs; the caller guarantees room for n / step + 2 outputs. */
typedef struct { double step, pos; float prev; } v_rs;

static void rs_set(v_rs* r, int in_rate, int out_rate)
{
    r->step = (double)in_rate / (double)out_rate; r->pos = 0.0; r->prev = 0.0f;
}

static int rs_run(v_rs* r, const float* in, int n, float* out, int cap)
{
    int o = 0;
    while (o < cap) {
        int i = (int)r->pos;
        if (i >= n) break;
        float a = i == 0 ? r->prev : in[i - 1];
        out[o++] = a + (in[i] - a) * (float)(r->pos - i);
        r->pos += r->step;
    }
    r->pos -= n;
    if (r->pos < 0.0) r->pos = 0.0;
    if (n > 0) r->prev = in[n - 1];
    return o;
}

/* ---------------------------------------------------------------------------
 * Configuration (API contract)
 * -------------------------------------------------------------------------*/

static volatile int s_cfg_done = 0;
static volatile int s_mode = 1;           /* 0 off, 1 push-to-talk, 2 open mic */
static volatile int s_volume = 100;       /* 0..200 */
static volatile int s_ptt = 0;
static volatile int s_disabled = 1;       /* 0.2.1 release: off unless PS3_VOICE=1 */
static int   s_codec_bits = 3, s_codec_rate = 6000;
static float s_mic_gain = 1.0f, s_vad_abs = 0.0056f;
static int   s_log = 0;

static void v_cfg_init(void)
{
    if (s_cfg_done) return;
    const char* e;
    if ((e = getenv("PS3_VOICE_MODE")) && *e) { int m = atoi(e); s_mode = m < 0 ? 0 : m > 2 ? 2 : m; }
    if ((e = getenv("PS3_VOICE_VOLUME")) && *e) { int v = atoi(e); s_volume = v < 0 ? 0 : v > 200 ? 200 : v; }
    if ((e = getenv("PS3_VOICE")) && *e == '1') s_disabled = 0;
    if ((e = getenv("PS3_VOICE_LOG")) && *e == '1') s_log = 1;
    if ((e = getenv("PS3_VOICE_CODEC")) && *e) {
        int k = atoi(e); const char* b = strchr(e, 'k');
        int bits = b ? atoi(b + 1) : 0;
        if ((k == 6 || k == 8 || k == 16) && bits >= 2 && bits <= 4) { s_codec_rate = k * 1000; s_codec_bits = bits; }
    }
    if ((e = getenv("PS3_VOICE_MIC_GAIN")) && *e) { int g = atoi(e); if (g >= 10 && g <= 1000) s_mic_gain = g / 100.0f; }
    if ((e = getenv("PS3_VOICE_VAD_DB")) && *e) { int d = atoi(e); if (d <= -10 && d >= -80) s_vad_abs = (float)pow(10.0, d / 20.0); }
    s_cfg_done = 1;
}

/* ---------------------------------------------------------------------------
 * Ports
 * -------------------------------------------------------------------------*/

#define OQ_CAP      4096                   /* OUT_VOICE queue buffer bytes */
#define OQ_LIVE     (VC_FRAME_MAX * 12)    /* queued at most ~0.65 s (6k3); older frames are dropped, never sent stale */
#define JB_CAP      (MIX_RATE * 2)         /* jitter buffer: 2 s */
#define JB_PRIME    (MIX_RATE * 24 / 100)  /* start playing at 240 ms buffered ... */
#define JB_QUIET_MS 300                    /* ... or when the talker has paused this long */
#define JB_MAX      (MIX_RATE)             /* above 1 s buffered, trim to JB_TRIM */
#define JB_TRIM     (MIX_RATE / 2)
#define PARTY_MAX   8

typedef struct {
    int      in_use;
    u32      type;
    u16      threshold, mute;
    float    volume;
    u32      bitrate;
    /* OUT_VOICE: whole encoded frames back to back */
    uint8_t  oq[OQ_CAP];
    int      oq_len;
    /* IN_VOICE (and party streams): decoded audio at MIX_RATE */
    float*   jb;
    int      jb_r, jb_n, primed;
    uint64_t last_write_ms, last_talk_ms;
    v_rs     rs; int rs_rate;
    unsigned peer;                          /* party streams only */
} VPort;

static int      s_initialized = 0, s_started = 0;
static VPort    s_ports[CELL_VOICE_PORT_MAX];
static uint8_t  s_conn[CELL_VOICE_PORT_MAX][CELL_VOICE_PORT_MAX];   /* [in][out] */
static VPort    s_party[PARTY_MAX];
static VPort    s_party_out;                                      /* oq only */
static volatile int s_party_on = 0;
static uint64_t s_notify_key = 0;
static volatile uint64_t s_last_send_ms = 0, s_last_hear_ms = 0;
static volatile uint64_t s_last_drain_ms = 0;   /* the game (or the party relay) actually took mic frames */
static volatile int s_nomic = 0;

static int port_ok(CellVoicePortId id) { return id < CELL_VOICE_PORT_MAX && s_ports[id].in_use; }

static void jb_reset(VPort* p) { p->jb_r = p->jb_n = 0; p->primed = 0; p->rs_rate = 0; }

static void port_free(VPort* p)
{
    free(p->jb);
    memset(p, 0, sizeof(*p));
}

/* Append decoded frames (any rate) to a jitter buffer. Locked. */
static void jb_push_frames(VPort* p, const uint8_t* data, int len, uint64_t now)
{
    if (!p->jb) { p->jb = (float*)calloc(JB_CAP, sizeof(float)); if (!p->jb) return; jb_reset(p); }
    int16_t pcm[VC_MAX_SAMPLES];
    float   in[VC_MAX_SAMPLES], up[VC_MAX_SAMPLES * 3 + 8];
    while (len > 0) {
        int rate, used;
        int n = vc_decode(data, len, pcm, VC_MAX_SAMPLES, &rate, &used);
        if (!used) break;                                   /* not our format: drop */
        data += used; len -= used;
        if (n <= 0) continue;
        if (rate != p->rs_rate) { rs_set(&p->rs, rate, MIX_RATE); p->rs_rate = rate; }
        for (int i = 0; i < n; i++) in[i] = pcm[i] * (1.0f / 32768.0f);
        int m = rs_run(&p->rs, in, n, up, (int)(sizeof(up) / sizeof(up[0])));
        for (int i = 0; i < m; i++) {
            if (p->jb_n == JB_CAP) { p->jb_r = (p->jb_r + 1) % JB_CAP; p->jb_n--; }
            p->jb[(p->jb_r + p->jb_n) % JB_CAP] = up[i];
            p->jb_n++;
        }
    }
    if (p->jb_n > JB_MAX) {                                 /* latency cap */
        int drop = p->jb_n - JB_TRIM;
        p->jb_r = (p->jb_r + drop) % JB_CAP; p->jb_n -= drop;
    }
    p->last_write_ms = now;
}

/* Add up to n samples of this stream into out[]. Locked. */
static void jb_mix(VPort* p, float* out, int n, float gain, uint64_t now)
{
    if (!p->jb || p->jb_n == 0) { p->primed = 0; return; }
    if (!p->primed) {
        if (p->jb_n >= JB_PRIME || now - p->last_write_ms >= JB_QUIET_MS) p->primed = 1;
        else return;
    }
    int k = p->jb_n < n ? p->jb_n : n;
    float peak = 0.0f;
    for (int i = 0; i < k; i++) {
        float v = p->jb[(p->jb_r + i) % JB_CAP];
        float a = v < 0 ? -v : v; if (a > peak) peak = a;
        out[i] += v * gain;
    }
    p->jb_r = (p->jb_r + k) % JB_CAP; p->jb_n -= k;
    if (p->jb_n == 0) p->primed = 0;                        /* underrun: re-buffer */
    if (peak > 0.02f) { p->last_talk_ms = now; s_last_hear_ms = now; }
}

/* Is this IN port feeding any live output (speaker or PCM out)? Locked. */
static int in_port_heard(int in)
{
    for (int o = 0; o < CELL_VOICE_PORT_MAX; o++)
        if (s_conn[in][o] && s_ports[o].in_use && !s_ports[o].mute &&
            (s_ports[o].type == CELL_VOICE_PORT_OUT_SECONDARY || s_ports[o].type == CELL_VOICE_PORT_OUT_PCMAUDIO))
            return 1;
    return 0;
}

/* Playback mix at MIX_RATE: every remote talker. Returns 1 if anything played. */
static int mix_pull(float* out, int n)
{
    memset(out, 0, sizeof(float) * (size_t)n);
    if (s_mode == 0) return 0;
    uint64_t now = v_now_ms();
    float master = s_volume / 100.0f;
    V_LOCK();
    int any = 0;
    if (s_initialized && s_started) {
        for (int i = 0; i < CELL_VOICE_PORT_MAX; i++) {
            VPort* p = &s_ports[i];
            if (!p->in_use || p->type != CELL_VOICE_PORT_IN_VOICE) continue;
            if (p->mute || !in_port_heard(i)) { if (p->jb) jb_reset(p); continue; }
            float vol = p->volume > 0.0f && p->volume <= 4.0f ? p->volume : 1.0f;
            jb_mix(p, out, n, master * vol, now); any = 1;
        }
    }
    if (s_party_on)
        for (int i = 0; i < PARTY_MAX; i++)
            if (s_party[i].in_use) { jb_mix(&s_party[i], out, n, master, now); any = 1; }
    V_UNLOCK();
    for (int i = 0; i < n; i++) out[i] = out[i] > 1.0f ? 1.0f : out[i] < -1.0f ? -1.0f : out[i];
    return any;
}

/* ---------------------------------------------------------------------------
 * Microphone pipeline (worker thread only, except the locked enqueue)
 * -------------------------------------------------------------------------*/

static struct {
    int      dev_rate, rate, bits, fsamp;
    v_bq     hp, lp1, lp2;
    v_rs     rs;
    float    acc[VC_MAX_SAMPLES * 2];
    int      acc_n;
    vc_state enc;
    float    noise;
    int      hang;                     /* frames the gate stays open */
    int      was_open;
    uint8_t  prev[VC_FRAME_MAX]; int prev_len;
} M;

static void mic_reset(int dev_rate)
{
    memset(&M, 0, sizeof(M));
    M.dev_rate = dev_rate;
    M.rate = s_codec_rate; M.bits = s_codec_bits; M.fsamp = vc_frame_samples(M.bits);
    bq_set(&M.hp, dev_rate, 100.0, 1);
    bq_set(&M.lp1, dev_rate, M.rate * 0.42, 0);
    bq_set(&M.lp2, dev_rate, M.rate * 0.42, 0);
    rs_set(&M.rs, dev_rate, M.rate);
    M.noise = 0.003f;
}

/* Queue a frame into an OUT queue, dropping the oldest frames when full. */
static void oq_push(VPort* p, const uint8_t* f, int len)
{
    while (p->oq_len + len > OQ_LIVE && p->oq_len > 0) {
        int first = VC_HDR + p->oq[1];
        if (first > p->oq_len) first = p->oq_len;
        memmove(p->oq, p->oq + first, (size_t)(p->oq_len - first));
        p->oq_len -= first;
    }
    memcpy(p->oq + p->oq_len, f, (size_t)len);
    p->oq_len += len;
}

/* Hand whole frames (<= cap bytes) out of a queue; returns bytes. Locked. */
static int oq_pop(VPort* p, uint8_t* dst, int cap)
{
    int got = 0;
    while (got < p->oq_len) {
        int f = VC_HDR + p->oq[got + 1];
        if (got + f > p->oq_len || got + f > cap) break;
        got += f;
    }
    if (got) {
        memcpy(dst, p->oq, (size_t)got);
        memmove(p->oq, p->oq + got, (size_t)(p->oq_len - got));
        p->oq_len -= got;
    }
    return got;
}

static int oq_whole(const VPort* p, int cap)
{
    int got = 0;
    while (got < p->oq_len) {
        int f = VC_HDR + p->oq[got + 1];
        if (got + f > p->oq_len || got + f > cap) break;
        got += f;
    }
    return got;
}

/* One codec frame is ready in M.acc: gate it and queue it. */
static void mic_frame(void)
{
    int16_t pcm[VC_MAX_SAMPLES];
    double e = 0.0;
    for (int i = 0; i < M.fsamp; i++) {
        float x = M.acc[i] * s_mic_gain;
        x = x > 1.0f ? 1.0f : x < -1.0f ? -1.0f : x;
        e += (double)x * x;
        pcm[i] = (int16_t)lrintf(x * 32767.0f);
    }
    float rms = (float)sqrt(e / M.fsamp);
    int frame_ms = M.fsamp * 1000 / M.rate;

    int mode = s_mode, open = 0;
    if (mode == 1) {
        if (s_ptt) { open = 1; M.hang = (250 + frame_ms - 1) / frame_ms; }
        else if (M.hang > 0) { open = 1; M.hang--; }
    } else if (mode == 2) {
        float thr = M.noise * 3.0f; if (thr < s_vad_abs) thr = s_vad_abs;
        if (rms > thr) { open = 1; M.hang = (400 + frame_ms - 1) / frame_ms; }
        else {
            if (M.hang > 0) { open = 1; M.hang--; }
            if (rms < M.noise) M.noise = M.noise * 0.8f + rms * 0.2f;   /* the floor follows quiet frames only */
            else               M.noise = M.noise * 1.01f + 1e-6f;
        }
    }

    uint8_t f[VC_FRAME_MAX];
    int len = vc_encode(&M.enc, pcm, M.fsamp, M.bits, M.rate, f);
    if (!open) { memcpy(M.prev, f, (size_t)len); M.prev_len = len; M.was_open = 0; return; }

    uint64_t now = v_now_ms();
    int sent = 0;
    V_LOCK();
    int game = 0;
    if (s_initialized && s_started) {
        for (int i = 0; i < CELL_VOICE_PORT_MAX; i++) {
            if (!s_ports[i].in_use || s_ports[i].type != CELL_VOICE_PORT_IN_MIC || s_ports[i].mute) continue;
            for (int o = 0; o < CELL_VOICE_PORT_MAX; o++) {
                if (!s_conn[i][o] || !s_ports[o].in_use || s_ports[o].type != CELL_VOICE_PORT_OUT_VOICE) continue;
                if (!M.was_open && M.prev_len) oq_push(&s_ports[o], M.prev, M.prev_len);   /* pre-roll */
                oq_push(&s_ports[o], f, len);
                game = 1;
            }
        }
    }
    if (!game && s_party_on) {
        if (!M.was_open && M.prev_len) oq_push(&s_party_out, M.prev, M.prev_len);
        oq_push(&s_party_out, f, len);
        sent = 1;
    }
    V_UNLOCK();
    if (game || sent) s_last_send_ms = now;
    M.was_open = 1;
    M.prev_len = 0;
}

/* Feed mono device-rate audio. */
static void mic_process(const float* x, int n)
{
    float tmp[256], out[256 * 2 + 8];   /* device rate >= codec rate / 2 */
    while (n > 0) {
        int k = n > 256 ? 256 : n;
        for (int i = 0; i < k; i++) tmp[i] = bq_run(&M.lp2, bq_run(&M.lp1, bq_run(&M.hp, x[i])));
        int m = rs_run(&M.rs, tmp, k, out, (int)(sizeof(out) / sizeof(out[0])));
        for (int i = 0; i < m; i++) {
            M.acc[M.acc_n++] = out[i];
            if (M.acc_n == M.fsamp) { mic_frame(); M.acc_n = 0; }
        }
        x += k; n -= k;
    }
}

/* ---------------------------------------------------------------------------
 * WASAPI worker
 * -------------------------------------------------------------------------*/

static volatile int s_worker_started = 0;

#if VOICE_DEVICES

typedef struct {
    IAudioClient* client;
    void*         svc;                /* IAudioCaptureClient* / IAudioRenderClient* */
    int           rate, ch, is_float, bits;
    UINT32        buf_frames;
    uint64_t      retry_ms;
} VDev;

static VDev   s_cap, s_ren;
static v_rs   s_rs_out;
static v_bq   s_lp_out;
static float  s_rfifo[16384];
static int    s_rfifo_n = 0;

static void dev_close(VDev* d)
{
    if (d->client) d->client->lpVtbl->Stop(d->client);
    if (d->svc) ((IUnknown*)d->svc)->lpVtbl->Release((IUnknown*)d->svc);
    if (d->client) d->client->lpVtbl->Release(d->client);
    d->client = NULL; d->svc = NULL;
}

static IMMDevice* dev_default(EDataFlow flow)
{
    IMMDeviceEnumerator* en = NULL; IMMDevice* dev = NULL;
    if (FAILED(CoCreateInstance(&v_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                                &v_IID_IMMDeviceEnumerator, (void**)&en)) || !en)
        return NULL;
    if (FAILED(en->lpVtbl->GetDefaultAudioEndpoint(en, flow, eCommunications, &dev)) || !dev) {
        dev = NULL;
        if (FAILED(en->lpVtbl->GetDefaultAudioEndpoint(en, flow, eConsole, &dev))) dev = NULL;
    }
    en->lpVtbl->Release(en);
    return dev;
}

static int dev_open(VDev* d, EDataFlow flow)
{
    IMMDevice* dev = dev_default(flow);
    if (!dev) return -1;
    HRESULT hr = dev->lpVtbl->Activate(dev, &v_IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&d->client);
    dev->lpVtbl->Release(dev);
    if (FAILED(hr) || !d->client) { d->client = NULL; return -1; }
    WAVEFORMATEX* wf = NULL;
    if (FAILED(d->client->lpVtbl->GetMixFormat(d->client, &wf)) || !wf) { dev_close(d); return -1; }
    d->rate = (int)wf->nSamplesPerSec; d->ch = wf->nChannels; d->bits = wf->wBitsPerSample;
    d->is_float = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (wf->wFormatTag == 0xFFFE && wf->cbSize >= 22) {
        GUID sub; memcpy(&sub, (const BYTE*)wf + 24, sizeof sub);   /* WAVEFORMATEXTENSIBLE.SubFormat */
        d->is_float = memcmp(&sub, &v_SUBTYPE_FLOAT, sizeof sub) == 0;
    }
    int ok_fmt = d->rate >= 8000 && d->ch >= 1 && (d->is_float ? d->bits == 32 : (d->bits == 16 || d->bits == 24 || d->bits == 32));
    hr = ok_fmt ? d->client->lpVtbl->Initialize(d->client, AUDCLNT_SHAREMODE_SHARED, 0,
                                                2000000 /* 200 ms */, 0, wf, NULL) : E_FAIL;
    CoTaskMemFree(wf);
    if (FAILED(hr)) { dev_close(d); return -1; }
    d->client->lpVtbl->GetBufferSize(d->client, &d->buf_frames);
    hr = d->client->lpVtbl->GetService(d->client, flow == eCapture ? &v_IID_IAudioCaptureClient
                                                                   : &v_IID_IAudioRenderClient, &d->svc);
    if (FAILED(hr) || !d->svc) { d->svc = NULL; dev_close(d); return -1; }
    {   /* Streams on the communications device make Windows duck every other
         * sound by 80% (Sound > Communications default), the game included.
         * Opt this session out of that; failure is harmless. */
        IAudioSessionControl* sc = NULL; IAudioSessionControl2* sc2 = NULL;
        if (SUCCEEDED(d->client->lpVtbl->GetService(d->client, &v_IID_IAudioSessionControl, (void**)&sc)) && sc) {
            if (SUCCEEDED(sc->lpVtbl->QueryInterface(sc, &v_IID_IAudioSessionControl2, (void**)&sc2)) && sc2) {
                sc2->lpVtbl->SetDuckingPreference(sc2, TRUE);
                sc2->lpVtbl->Release(sc2);
            }
            sc->lpVtbl->Release(sc);
        }
    }
    if (FAILED(d->client->lpVtbl->Start(d->client))) { dev_close(d); return -1; }
    printf("[cellVoice] %s open: %d Hz, %d ch, %d-bit %s\n", flow == eCapture ? "microphone" : "speaker",
           d->rate, d->ch, d->bits, d->is_float ? "float" : "pcm");
    return 0;
}

static float dev_sample(const VDev* d, const BYTE* p)
{
    if (d->is_float) { float f; memcpy(&f, p, 4); return f; }
    if (d->bits == 16) { int16_t s; memcpy(&s, p, 2); return s / 32768.0f; }
    if (d->bits == 24) { int32_t s = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24); return s / 2147483648.0f; }
    int32_t s; memcpy(&s, p, 4); return s / 2147483648.0f;
}

static void dev_put(const VDev* d, BYTE* p, float v)
{
    if (d->is_float) { memcpy(p, &v, 4); return; }
    v = v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : v;
    if (d->bits == 16) { int16_t s = (int16_t)lrintf(v * 32767.0f); memcpy(p, &s, 2); return; }
    int32_t s = (int32_t)lrint(v * 2147483647.0);
    if (d->bits == 24) { p[0] = (BYTE)(s >> 8); p[1] = (BYTE)(s >> 16); p[2] = (BYTE)(s >> 24); return; }
    memcpy(p, &s, 4);
}

/* Drain the capture device into the mic pipeline. Returns -1 on device loss. */
static int cap_pump(void)
{
    IAudioCaptureClient* cc = (IAudioCaptureClient*)s_cap.svc;
    const int bpf = s_cap.ch * (s_cap.bits / 8);
    for (int guard = 0; guard < 64; guard++) {
        UINT32 pk = 0;
        if (FAILED(cc->lpVtbl->GetNextPacketSize(cc, &pk))) return -1;
        if (pk == 0) return 0;
        BYTE* data = NULL; UINT32 frames = 0; DWORD flags = 0;
        if (FAILED(cc->lpVtbl->GetBuffer(cc, &data, &frames, &flags, NULL, NULL))) return -1;
        float mono[512];
        for (UINT32 i = 0; i < frames; ) {
            int k = frames - i > 512 ? 512 : (int)(frames - i);
            for (int j = 0; j < k; j++) {
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) { mono[j] = 0.0f; continue; }
                const BYTE* fp = data + (size_t)(i + j) * bpf;
                float s = 0.0f;
                for (int c = 0; c < s_cap.ch; c++) s += dev_sample(&s_cap, fp + c * (s_cap.bits / 8));
                mono[j] = s / s_cap.ch;
            }
            mic_process(mono, k);
            i += k;
        }
        cc->lpVtbl->ReleaseBuffer(cc, frames);
    }
    return 0;
}

/* Keep ~80 ms queued on the speaker. Returns -1 on device loss. */
static int ren_pump(void)
{
    IAudioRenderClient* rc = (IAudioRenderClient*)s_ren.svc;
    UINT32 pad = 0;
    if (FAILED(s_ren.client->lpVtbl->GetCurrentPadding(s_ren.client, &pad))) return -1;
    UINT32 target = (UINT32)(s_ren.rate * 8 / 100);
    if (target > s_ren.buf_frames) target = s_ren.buf_frames;
    if (pad >= target) return 0;
    int n = (int)(target - pad);
    if (n > 4096) n = 4096;
    int any = 0;
    while (s_rfifo_n < n) {
        float in[64];
        any |= mix_pull(in, 64);
        for (int i = 0; i < 64; i++) in[i] = bq_run(&s_lp_out, in[i]);
        s_rfifo_n += rs_run(&s_rs_out, in, 64, s_rfifo + s_rfifo_n, (int)(sizeof(s_rfifo) / sizeof(s_rfifo[0])) - s_rfifo_n);
    }
    BYTE* data = NULL;
    if (FAILED(rc->lpVtbl->GetBuffer(rc, (UINT32)n, &data))) return -1;
    const int bps = s_ren.bits / 8, bpf = s_ren.ch * bps;
    memset(data, 0, (size_t)n * bpf);
    if (any) {
        for (int i = 0; i < n; i++)
            for (int c = 0; c < s_ren.ch && c < 2; c++)    /* front left/right only */
                dev_put(&s_ren, data + (size_t)i * bpf + c * bps, s_rfifo[i]);
    }
    rc->lpVtbl->ReleaseBuffer(rc, (UINT32)n, any ? 0 : AUDCLNT_BUFFERFLAGS_SILENT);
    memmove(s_rfifo, s_rfifo + n, sizeof(float) * (size_t)(s_rfifo_n - n));
    s_rfifo_n -= n;
    return 0;
}

/* The game starts libvoice at boot (Init + Start show in every log, story
 * mode included) and never stops it, so "started" alone would keep the
 * microphone open (Windows mic icon, communications ducking) all game long.
 * Open the devices only while someone can hear us: the game has a remote
 * player's IN_VOICE port (0x3F6F20, made per peer slot), or party voice is
 * on. 3 s linger so peer-slot churn does not reopen the devices. */
static uint64_t s_live_until = 0;
static int voice_needed(uint64_t now)
{
    if (s_party_on) return 1;
    int remote = 0;
    V_LOCK();
    if (s_initialized && s_started)
        for (int i = 0; i < CELL_VOICE_PORT_MAX && !remote; i++)
            remote = s_ports[i].in_use && s_ports[i].type == CELL_VOICE_PORT_IN_VOICE;
    V_UNLOCK();
    if (remote) s_live_until = now + 3000;
    return now < s_live_until;
}

static unsigned __stdcall voice_worker(void* arg)
{
    (void)arg;
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int com = SUCCEEDED(hr);
    uint64_t next_probe = 0;
    for (;;) {
        uint64_t now = v_now_ms();
        int active = !s_disabled && voice_needed(now);
        int want = active && s_mode != 0;

        if (!want) {
            if (s_cap.client) { dev_close(&s_cap); printf("[cellVoice] microphone closed\n"); }
            if (s_ren.client) dev_close(&s_ren);
            if (!s_disabled && now >= next_probe) {          /* bit2 for the menu, cheap */
                IMMDevice* d = dev_default(eCapture);
                s_nomic = d == NULL;
                if (d) d->lpVtbl->Release(d);
                next_probe = now + 5000;
            }
            Sleep(active ? 20 : 200);
            continue;
        }

        if (!s_cap.client && now >= s_cap.retry_ms) {
            if (dev_open(&s_cap, eCapture) == 0) { mic_reset(s_cap.rate); s_nomic = 0; }
            else { s_nomic = 1; s_cap.retry_ms = now + 3000; }
        }
        if (!s_ren.client && now >= s_ren.retry_ms) {
            if (dev_open(&s_ren, eRender) == 0) {
                rs_set(&s_rs_out, MIX_RATE, s_ren.rate);
                bq_set(&s_lp_out, MIX_RATE, 3800.0, 0);
                s_rfifo_n = 0;
            } else s_ren.retry_ms = now + 3000;
        }
        if (s_cap.client && cap_pump() < 0) {
            printf("[cellVoice] microphone lost, retrying\n");
            dev_close(&s_cap); s_cap.retry_ms = now + 3000; s_nomic = 1;
        }
        if (s_ren.client && ren_pump() < 0) {
            printf("[cellVoice] speaker lost, retrying\n");
            dev_close(&s_ren); s_ren.retry_ms = now + 3000;
        }
        Sleep(10);
    }
    if (com) CoUninitialize();
    return 0;
}

static void worker_ensure(void)
{
    if (s_worker_started) return;
    if (InterlockedCompareExchange((volatile LONG*)&s_worker_started, 1, 0) != 0) return;
    v_cfg_init();
    if (s_disabled) { s_nomic = 1; printf("[cellVoice] PS3_VOICE=0: voice devices off\n"); return; }
    uintptr_t h = _beginthreadex(NULL, 0, voice_worker, NULL, 0, NULL);
    if (h) { SetThreadPriority((HANDLE)h, THREAD_PRIORITY_ABOVE_NORMAL); CloseHandle((HANDLE)h); }
    else s_nomic = 1;
    printf("[cellVoice] voice worker %s (mode %d, volume %d, codec %dk%d)\n", h ? "started" : "FAILED",
           s_mode, s_volume, s_codec_rate / 1000, s_codec_bits);
}

#else  /* no devices: tests / non-Windows */

static void worker_ensure(void)
{
    if (s_worker_started) return;
    s_worker_started = 1;
    v_cfg_init();
#ifndef PS3_VOICE_TEST
    s_nomic = 1;
#endif
}

#endif

/* ---------------------------------------------------------------------------
 * API contract
 * -------------------------------------------------------------------------*/

void voice_cfg_mode(int mode)
{
    v_cfg_init();
    s_mode = mode < 0 ? 0 : mode > 2 ? 2 : mode;
    worker_ensure();
}

void voice_cfg_volume(int pct)
{
    v_cfg_init();
    s_volume = pct < 0 ? 0 : pct > 200 ? 200 : pct;
}

void voice_ptt(int down) { s_ptt = down ? 1 : 0; }

int voice_status(void)
{
    worker_ensure();
    uint64_t now = v_now_ms();
    int st = 0;
    /* bit0 only while frames are really leaving: gate open AND the game's voice
     * thread (every 160 ms) or the party relay drained the queue recently. */
    if (s_mode != 0 && s_last_send_ms && now - s_last_send_ms < 250 &&
        s_last_drain_ms && now - s_last_drain_ms < 600) st |= VOICE_STATUS_SENDING;
    if (s_mode != 0 && s_last_hear_ms && now - s_last_hear_ms < 300) st |= VOICE_STATUS_HEARING;
    if (s_nomic) st |= VOICE_STATUS_NO_MIC;
    return st;
}

void voice_party_enable(int on)
{
    worker_ensure();
    V_LOCK();
    s_party_on = on ? 1 : 0;
    if (!on) {
        for (int i = 0; i < PARTY_MAX; i++) port_free(&s_party[i]);
        s_party_out.oq_len = 0;
    }
    V_UNLOCK();
}

int voice_party_pull(unsigned char* out, int cap)
{
    if (!out || cap <= 0) return 0;
    V_LOCK();
    int n = 0;
    if (s_party_out.oq_len) {                                 /* exactly one frame */
        int f = VC_HDR + s_party_out.oq[1];
        if (f <= cap && f <= s_party_out.oq_len) n = oq_pop(&s_party_out, out, f);
    }
    V_UNLOCK();
    if (n > 0) s_last_drain_ms = v_now_ms();
    return n;
}

void voice_party_push(unsigned peer, const unsigned char* data, int len)
{
    if (!data || len <= 0 || len > 4096) return;
    uint64_t now = v_now_ms();
    V_LOCK();
    if (s_party_on) {
        VPort* p = NULL; VPort* free_slot = NULL; VPort* oldest = &s_party[0];
        for (int i = 0; i < PARTY_MAX; i++) {
            if (s_party[i].in_use && s_party[i].peer == peer) { p = &s_party[i]; break; }
            if (!s_party[i].in_use && !free_slot) free_slot = &s_party[i];
            if (s_party[i].last_write_ms < oldest->last_write_ms) oldest = &s_party[i];
        }
        if (!p) {
            p = free_slot ? free_slot : (port_free(oldest), oldest);
            p->in_use = 1; p->peer = peer; p->type = CELL_VOICE_PORT_IN_VOICE; p->volume = 1.0f;
        }
        jb_push_frames(p, data, len, now);
    }
    V_UNLOCK();
}

/* ---------------------------------------------------------------------------
 * cellVoice
 * -------------------------------------------------------------------------*/

s32 cellVoiceInit(const CellVoiceInitParam* param)
{
    uint32_t ea = (uint32_t)(uintptr_t)param;
    v_cfg_init();
    printf("[cellVoice] Init(version=%u appType=0x%X)\n", ea ? vm_read32(ea + 4) : 0, ea ? vm_read32(ea + 8) : 0);
    V_LOCK();
    if (s_initialized) { V_UNLOCK(); return (s32)CELL_VOICE_ERROR_LIBVOICE_INITIALIZED; }
    for (int i = 0; i < CELL_VOICE_PORT_MAX; i++) port_free(&s_ports[i]);
    memset(s_conn, 0, sizeof(s_conn));
    s_initialized = 1;
    s_started = 0;
    V_UNLOCK();
    worker_ensure();
    return CELL_OK;
}

s32 cellVoiceInitEx(const CellVoiceInitParam* param) { return cellVoiceInit(param); }

s32 cellVoiceEnd(void)
{
    printf("[cellVoice] End()\n");
    V_LOCK();
    if (!s_initialized) { V_UNLOCK(); return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT; }
    for (int i = 0; i < CELL_VOICE_PORT_MAX; i++) port_free(&s_ports[i]);
    memset(s_conn, 0, sizeof(s_conn));
    s_initialized = 0;
    s_started = 0;
    V_UNLOCK();
    return CELL_OK;
}

s32 cellVoiceCreateNotifyEventQueue(u32* id, u64* key)
{
    uint32_t id_ea = (uint32_t)(uintptr_t)id, key_ea = (uint32_t)(uintptr_t)key;
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    if (!id_ea || !key_ea) return (s32)CELL_VOICE_ERROR_ADDRESS_INVALID;
    /* A real queue, so the game's own sys_event_queue_destroy at shutdown
     * finds it. Distinct key range from cellAudio's (0x8000000000000001+). */
    static uint64_t s_next_key = 0x80000000A0000001ull;
    uint64_t k = s_next_key++;
    uint32_t qid = sys_event_queue_create_direct(k, 32);
    if (!qid) return (s32)CELL_VOICE_ERROR_EVENT_QUEUE;
    vm_write32(id_ea, qid);
    vm_write64(key_ea, k);
    return CELL_OK;
}

s32 cellVoiceSetNotifyEventQueue(u64 key, u64 source)
{
    (void)source;
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    s_notify_key = key;   /* no events are posted: the game never receives on it */
    return CELL_OK;
}

s32 cellVoiceRemoveNotifyEventQueue(u64 key)
{
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    if (key == s_notify_key) s_notify_key = 0;
    return CELL_OK;
}

/* 2026-12-02: firmware order r3 = id out, r4 = param (lifted 0x3F6D88). Keep no comment after the ")": gen_hle_nids.py DEF_RE. */
s32 cellVoiceCreatePort(CellVoicePortId* portId, const CellVoicePortParam* param)
{
    uint32_t pa = (uint32_t)(uintptr_t)param, ida = (uint32_t)(uintptr_t)portId;
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    if (!pa || !ida) return (s32)CELL_VOICE_ERROR_ADDRESS_INVALID;
    u32 type = vm_read32(pa + 0x00);
    if (type > CELL_VOICE_PORT_OUT_SECONDARY) return (s32)CELL_VOICE_ERROR_ARGUMENT_INVALID;
    V_LOCK();
    int slot = -1;
    for (int i = 0; i < CELL_VOICE_PORT_MAX; i++) if (!s_ports[i].in_use) { slot = i; break; }
    if (slot < 0) { V_UNLOCK(); return (s32)CELL_VOICE_ERROR_RESOURCE_INSUFFICIENT; }
    VPort* p = &s_ports[slot];
    port_free(p);
    p->in_use = 1;
    p->type = type;
    p->threshold = vm_read16(pa + 0x04);
    p->mute = vm_read16(pa + 0x06);
    p->volume = vm_read_f32(pa + 0x08);
    p->bitrate = vm_read32(pa + 0x0C);
    for (int i = 0; i < CELL_VOICE_PORT_MAX; i++) { s_conn[slot][i] = 0; s_conn[i][slot] = 0; }
    u32 thr = p->threshold, br = p->bitrate;
    V_UNLOCK();
    vm_write32(ida, (u32)slot);
    if (s_log) printf("[cellVoice] CreatePort type=%u threshold=%u bitrate=%u -> %d\n", type, thr, br, slot);
    return CELL_OK;
}

s32 cellVoiceDeletePort(CellVoicePortId portId)
{
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    V_LOCK();
    if (!port_ok(portId)) { V_UNLOCK(); return (s32)CELL_VOICE_ERROR_PORT_INVALID; }
    port_free(&s_ports[portId]);
    for (int i = 0; i < CELL_VOICE_PORT_MAX; i++) { s_conn[portId][i] = 0; s_conn[i][portId] = 0; }
    V_UNLOCK();
    return CELL_OK;
}

s32 cellVoiceResetPort(CellVoicePortId portId)
{
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    V_LOCK();
    if (!port_ok(portId)) { V_UNLOCK(); return (s32)CELL_VOICE_ERROR_PORT_INVALID; }
    s_ports[portId].oq_len = 0;
    jb_reset(&s_ports[portId]);
    V_UNLOCK();
    return CELL_OK;
}

static int is_in_type(u32 t)  { return t == CELL_VOICE_PORT_IN_MIC || t == CELL_VOICE_PORT_IN_PCMAUDIO || t == CELL_VOICE_PORT_IN_VOICE; }

s32 cellVoiceConnectIPortToOPort(CellVoicePortId inPortId, CellVoicePortId outPortId)
{
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    V_LOCK();
    if (!port_ok(inPortId) || !port_ok(outPortId)) { V_UNLOCK(); return (s32)CELL_VOICE_ERROR_PORT_INVALID; }
    if (!is_in_type(s_ports[inPortId].type) || is_in_type(s_ports[outPortId].type)) {
        V_UNLOCK(); return (s32)CELL_VOICE_ERROR_TOPOLOGY;
    }
    s_conn[inPortId][outPortId] = 1;
    V_UNLOCK();
    return CELL_OK;
}

s32 cellVoiceDisconnectIPortFromOPort(CellVoicePortId inPortId, CellVoicePortId outPortId)
{
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    V_LOCK();
    if (!port_ok(inPortId) || !port_ok(outPortId)) { V_UNLOCK(); return (s32)CELL_VOICE_ERROR_PORT_INVALID; }
    s_conn[inPortId][outPortId] = 0;
    V_UNLOCK();
    return CELL_OK;
}

s32 cellVoiceStart(void)
{
    printf("[cellVoice] Start()\n");
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    s_started = 1;
    worker_ensure();
    return CELL_OK;
}

s32 cellVoiceStartEx(const void* param) { (void)param; return cellVoiceStart(); }

s32 cellVoiceStop(void)
{
    printf("[cellVoice] Stop()\n");
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    s_started = 0;
    return CELL_OK;
}

s32 cellVoiceSetNotifyEventType(u32 eventType, u32 enableFlag)
{
    (void)eventType; (void)enableFlag;
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    return CELL_OK;
}

s32 cellVoiceSetMuteFlag(CellVoicePortId portId, u32 muteFlag)
{
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    V_LOCK();
    if (!port_ok(portId)) { V_UNLOCK(); return (s32)CELL_VOICE_ERROR_PORT_INVALID; }
    s_ports[portId].mute = muteFlag ? 1 : 0;
    V_UNLOCK();
    return CELL_OK;
}

s32 cellVoiceGetMuteFlag(CellVoicePortId portId, u16* muteFlag)
{
    uint32_t ea = (uint32_t)(uintptr_t)muteFlag;
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    if (!port_ok(portId)) return (s32)CELL_VOICE_ERROR_PORT_INVALID;
    if (!ea) return (s32)CELL_VOICE_ERROR_ADDRESS_INVALID;
    vm_write16(ea, s_ports[portId].mute);
    return CELL_OK;
}

/* The generic HLE adapter passes GPRs only, so a float argument (f1) never
 * arrives here; the port keeps the volume it was created with. */
s32 cellVoiceSetVolume(CellVoicePortId portId, float volume)
{
    (void)volume;
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    if (!port_ok(portId)) return (s32)CELL_VOICE_ERROR_PORT_INVALID;
    return CELL_OK;
}

s32 cellVoiceGetBitRate(CellVoicePortId portId, u32* bitrate)
{
    uint32_t ea = (uint32_t)(uintptr_t)bitrate;
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    if (!port_ok(portId)) return (s32)CELL_VOICE_ERROR_PORT_INVALID;
    if (!ea) return (s32)CELL_VOICE_ERROR_ADDRESS_INVALID;
    vm_write32(ea, s_ports[portId].bitrate);
    return CELL_OK;
}

s32 cellVoiceSetBitRate(CellVoicePortId portId, u32 bitrate)
{
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    if (!port_ok(portId)) return (s32)CELL_VOICE_ERROR_PORT_INVALID;
    s_ports[portId].bitrate = bitrate;   /* our codec rate is PS3_VOICE_CODEC, not this */
    return CELL_OK;
}

s32 cellVoiceGetPortInfo(CellVoicePortId portId, CellVoiceBasePortInfo* info)
{
    uint32_t ea = (uint32_t)(uintptr_t)info;
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    if (!ea) return (s32)CELL_VOICE_ERROR_ADDRESS_INVALID;
    V_LOCK();
    if (!port_ok(portId)) { V_UNLOCK(); return (s32)CELL_VOICE_ERROR_PORT_INVALID; }
    VPort* p = &s_ports[portId];
    u32 num = 0, frame = 0;
    u16 edges = 0;
    for (int i = 0; i < CELL_VOICE_PORT_MAX; i++) edges += is_in_type(p->type) ? s_conn[portId][i] : s_conn[i][portId];
    switch (p->type) {
    case CELL_VOICE_PORT_OUT_VOICE:                      /* whole frames ready, as many as fit 128 B */
        num = (u32)oq_whole(p, VC_FRAME_MAX);
        frame = VC_FRAME_MAX;
        break;
    case CELL_VOICE_PORT_IN_VOICE:                       /* room to write (decoded on arrival) */
        num = (p->jb && p->jb_n > JB_MAX) ? 0 : 4096;
        frame = VC_FRAME_MAX;
        break;
    default:
        frame = (u32)(vc_frame_samples(s_codec_bits) * 2);
        break;
    }
    u32 state = s_started ? CELL_VOICE_PORTSTATE_RUNNING : CELL_VOICE_PORTSTATE_READY;
    u32 type = p->type;
    V_UNLOCK();
    vm_write32(ea + 0x00, type);
    vm_write32(ea + 0x04, state);
    vm_write16(ea + 0x08, edges);
    vm_write16(ea + 0x0A, 0);
    vm_write32(ea + 0x0C, 0);
    vm_write32(ea + 0x10, num);
    vm_write32(ea + 0x14, frame);
    return CELL_OK;
}

s32 cellVoiceWriteToIPort(CellVoicePortId portId, const void* data, u32* size)
{
    uint32_t da = (uint32_t)(uintptr_t)data, sa = (uint32_t)(uintptr_t)size;
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    if (!da || !sa) return (s32)CELL_VOICE_ERROR_ADDRESS_INVALID;
    u32 n = vm_read32(sa);
    if (n > 4096) n = 4096;
    uint8_t buf[4096];
    if (n) vm_memcpy_from(buf, da, n);
    uint64_t now = v_now_ms();
    V_LOCK();
    if (!port_ok(portId)) { V_UNLOCK(); return (s32)CELL_VOICE_ERROR_PORT_INVALID; }
    VPort* p = &s_ports[portId];
    if (p->type == CELL_VOICE_PORT_IN_VOICE && s_started && !p->mute && n)
        jb_push_frames(p, buf, (int)n, now);
    V_UNLOCK();
    vm_write32(sa, n);   /* all of it was taken */
    return CELL_OK;
}

s32 cellVoiceReadFromOPort(CellVoicePortId portId, void* data, u32* size)
{
    uint32_t da = (uint32_t)(uintptr_t)data, sa = (uint32_t)(uintptr_t)size;
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    if (!da || !sa) return (s32)CELL_VOICE_ERROR_ADDRESS_INVALID;
    u32 cap = vm_read32(sa);
    if (cap > OQ_CAP) cap = OQ_CAP;
    uint8_t buf[OQ_CAP];
    int got = 0;
    V_LOCK();
    if (!port_ok(portId)) { V_UNLOCK(); return (s32)CELL_VOICE_ERROR_PORT_INVALID; }
    if (s_ports[portId].type == CELL_VOICE_PORT_OUT_VOICE)
        got = oq_pop(&s_ports[portId], buf, (int)cap);
    V_UNLOCK();
    if (got) { vm_memcpy_to(da, buf, (size_t)got); s_last_drain_ms = v_now_ms(); }
    vm_write32(sa, (u32)got);
    return CELL_OK;
}

s32 cellVoiceSetCallback(CellVoiceEventCallback callback, void* arg)
{
    (void)callback; (void)arg;
    if (!s_initialized) return (s32)CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;
    return CELL_OK;
}
