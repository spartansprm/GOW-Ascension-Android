/* cellVoice self test: codec round trip + the game's exact port graph, with
 * no devices and no runtime (cellVoice.c is included directly, like
 * test_audio_ring.c does with cellAudio.c).
 * Windows: clang-cl /std:c17 -D_CRT_SECURE_NO_WARNINGS -I include -I libs/system
 *   -I libs/audio libs/audio/tests/test_voice.c -Fe:test_voice.exe
 */
#define PS3_VOICE_TEST 1
#include "../cellVoice.c"
#include <assert.h>

uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
uint32_t sys_event_queue_create_direct(uint64_t key, int32_t size) { (void)key; (void)size; return 0x2000123u; }

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

#define EA_PARAM 0x1000u
#define EA_ID    0x1100u
#define EA_KEY   0x1108u
#define EA_INFO  0x1200u
#define EA_SIZE  0x1300u
#define EA_BUF   0x2000u

static double goertzel_ratio(const float* x, int n, double f, double fs)
{
    double w = 2 * 3.14159265358979 * f / fs, c = 2 * cos(w), s1 = 0, s2 = 0, tot = 0;
    for (int i = 0; i < n; i++) { double s = x[i] + c * s1 - s2; s2 = s1; s1 = s; tot += (double)x[i] * x[i]; }
    double p = s1 * s1 + s2 * s2 - c * s1 * s2;          /* |X(f)|^2 */
    return tot > 0 ? (2.0 * p / n) / tot : 0;            /* share of energy at f */
}

static void codec_roundtrip(int rate, int bits)
{
    int fs = vc_frame_samples(bits), total = rate;      /* 1 s */
    vc_state st = {0, 0, 0};
    double sig = 0, err = 0;
    int bytes = 0, frames = 0, maxf = 0;
    for (int off = 0; off < total; off += fs) {
        int16_t in[VC_MAX_SAMPLES], out[VC_MAX_SAMPLES];
        int n = total - off < fs ? total - off : fs;
        for (int i = 0; i < n; i++) {
            double t = (double)(off + i) / rate;
            in[i] = (int16_t)(12000 * sin(2 * 3.14159265358979 * 440 * t) + 5000 * sin(2 * 3.14159265358979 * 1210 * t));
        }
        uint8_t f[VC_FRAME_MAX + 8];
        int len = vc_encode(&st, in, n, bits, rate, f);
        if (len > maxf) maxf = len;
        bytes += len; frames++;
        int r, used;
        int m = vc_decode(f, len, out, VC_MAX_SAMPLES, &r, &used);
        CHECK(m == n && r == rate && used == len, "decode %d/%d rate %d used %d/%d", m, n, r, used, len);
        for (int i = 0; i < n && i < m; i++) { sig += (double)in[i] * in[i]; err += (double)(in[i] - out[i]) * (in[i] - out[i]); }
    }
    double snr = 10 * log10(sig / (err > 0 ? err : 1));
    printf("codec %2dk%d: frame %3d B, %d frames/s, %5d B/s, SNR %.1f dB\n", rate / 1000, bits, maxf, frames, bytes, snr);
    CHECK(maxf <= 128, "frame too big");
    CHECK(snr > (bits == 4 ? 18 : bits == 3 ? 11 : 5), "SNR %.1f too low for %d bits", snr, bits);
}

static void make_port(u32 type, u32 bitrate)
{
    vm_write32(EA_PARAM + 0, type);
    vm_write16(EA_PARAM + 4, 100);
    vm_write16(EA_PARAM + 6, 0);
    vm_write_f32(EA_PARAM + 8, 1.0f);
    vm_write32(EA_PARAM + 0xC, bitrate);
}

static u32 create(u32 type, u32 bitrate)
{
    make_port(type, bitrate);
    s32 rc = cellVoiceCreatePort((CellVoicePortId*)(uintptr_t)EA_ID, (const CellVoicePortParam*)(uintptr_t)EA_PARAM);
    CHECK(rc == CELL_OK, "CreatePort(%u) rc %x", type, rc);
    return vm_read32(EA_ID);
}

/* Feed `sec` seconds of 48 kHz audio: sine at amp (0 = silence). */
static void feed(double sec, double amp, double f)
{
    static long long t0 = 0;
    float blk[480];
    int blocks = (int)(sec * 100);
    for (int b = 0; b < blocks; b++) {
        for (int i = 0; i < 480; i++, t0++) blk[i] = (float)(amp * sin(2 * 3.14159265358979 * f * t0 / 48000.0));
        mic_process(blk, 480);
    }
}

/* What the game's voice thread does: read whole chunks (<=128 B) until empty. */
static int drain(u32 out, uint8_t chunks[][128], int* lens, int maxc)
{
    int n = 0;
    for (;;) {
        vm_memset(EA_INFO, 0, 24);
        CHECK(cellVoiceGetPortInfo(out, (CellVoiceBasePortInfo*)(uintptr_t)EA_INFO) == CELL_OK, "GetPortInfo");
        u32 num = vm_read32(EA_INFO + 0x10);
        if (!num) break;
        vm_write32(EA_SIZE, num > 0x80 ? 0x80 : num);
        CHECK(cellVoiceReadFromOPort(out, (void*)(uintptr_t)EA_BUF, (u32*)(uintptr_t)EA_SIZE) == CELL_OK, "Read");
        u32 got = vm_read32(EA_SIZE);
        CHECK(got > 0 && got <= 128, "chunk size %u", got);
        if (!got || n >= maxc) break;
        vm_memcpy_from(chunks[n], EA_BUF, got);
        lens[n++] = (int)got;
    }
    return n;
}

int main(void)
{
    vm_base = (uint8_t*)calloc(1, 0x100000);
    assert(vm_base);

    codec_roundtrip(6000, 3); codec_roundtrip(6000, 4);
    codec_roundtrip(8000, 2); codec_roundtrip(8000, 3); codec_roundtrip(8000, 4);
    codec_roundtrip(16000, 4);

    { /* malformed and truncated input */
        int16_t out[VC_MAX_SAMPLES]; int r, used;
        uint8_t junk[40] = {0x12, 0x34};
        CHECK(vc_decode(junk, 40, out, VC_MAX_SAMPLES, &r, &used) == 0 && used == 0, "junk accepted");
        int16_t in[320] = {0}; vc_state st = {0, 0, 0}; uint8_t f[128];
        for (int i = 0; i < 320; i++) in[i] = (int16_t)(i * 50);
        int len = vc_encode(&st, in, 320, 3, 6000, f);
        int m = vc_decode(f, len - 30, out, VC_MAX_SAMPLES, &r, &used);
        CHECK(m == (len - 30 - VC_HDR) * 8 / 3 && used == len - 30, "truncated frame: %d samples", m);
    }

    /* The game's init (0x3F6C10) */
    v_cfg_init();
    vm_write32(EA_PARAM + 4, 100); vm_write32(EA_PARAM + 8, 0x20000000);
    CHECK(cellVoiceInit((const CellVoiceInitParam*)(uintptr_t)EA_PARAM) == CELL_OK, "Init");
    CHECK(cellVoiceCreateNotifyEventQueue((u32*)(uintptr_t)EA_ID, (u64*)(uintptr_t)EA_KEY) == CELL_OK, "CreateNotifyEventQueue");
    CHECK(vm_read32(EA_ID) == 0x2000123u && vm_read64(EA_KEY) != 0, "queue id/key not written");
    CHECK(cellVoiceSetNotifyEventQueue(vm_read64(EA_KEY), 1) == CELL_OK, "SetNotifyEventQueue");
    u32 mic = create(CELL_VOICE_PORT_IN_MIC, 0);
    u32 spk = create(CELL_VOICE_PORT_OUT_SECONDARY, 0);
    u32 out = create(CELL_VOICE_PORT_OUT_VOICE, 7300);
    CHECK(cellVoiceConnectIPortToOPort(mic, out) == CELL_OK, "Connect mic");
    CHECK(cellVoiceConnectIPortToOPort(out, mic) != CELL_OK, "reverse connect accepted");
    CHECK(cellVoiceStart() == CELL_OK, "Start");
    /* a remote player (0x3F6F20) */
    u32 rin = create(CELL_VOICE_PORT_IN_VOICE, 7300);
    CHECK(cellVoiceConnectIPortToOPort(rin, spk) == CELL_OK, "Connect remote");

    static uint8_t chunks[256][128]; static int lens[256];
    mic_reset(48000);

    /* push-to-talk, key up: nothing is sent */
    voice_cfg_mode(1); voice_ptt(0);
    feed(0.5, 0.3, 440);
    CHECK(drain(out, chunks, lens, 256) == 0, "PTT up but data sent");
    /* key down: 1 s of 440 Hz, drained every 160 ms like the game's voice thread */
    voice_ptt(1);
    int n = 0;
    for (int s = 0; s < 6; s++) { feed(0.16, 0.3, 440); n += drain(out, chunks + n, lens + n, 256 - n); }
    feed(0.04, 0.3, 440);
    CHECK(voice_status() & VOICE_STATUS_SENDING, "status bit0 not set while sending");
    voice_ptt(0);
    for (int s = 0; s < 3; s++) { feed(0.17, 0.0, 440); n += drain(out, chunks + n, lens + n, 256 - n); }   /* 250 ms hangover then stop */
    /* nobody draining: the queue keeps only the newest ~0.65 s (no stale voice) */
    voice_ptt(1); feed(2.0, 0.3, 440); voice_ptt(0); feed(0.4, 0.0, 440);
    { static uint8_t c2[64][128]; static int l2[64]; int k = drain(out, c2, l2, 64);
      printf("undrained 2 s: %d chunks kept\n", k); CHECK(k >= 10 && k <= 12, "stale queue kept %d chunks", k); }
    int bytes = 0; for (int i = 0; i < n; i++) bytes += lens[i];
    printf("PTT 1 s: %d chunks, %d bytes\n", n, bytes);
    CHECK(n >= 19 && n <= 26, "chunk count %d", n);

    /* deliver to the remote port like 0x3F6A5C, in bursts of 3 chunks every
     * 160 ms (the sender's voice thread period), while the speaker pulls */
    static float mix[MIX_RATE * 3];
    int got = 0, next = 0, heard = 0;
    for (int ms = 0; ms < 3000; ms += 10) {
        if (ms % 160 == 0)
            for (int k = 0; k < 3 && next < n; k++, next++) {
                vm_memcpy_to(EA_BUF, chunks[next], (size_t)lens[next]);
                vm_write32(EA_SIZE, (u32)lens[next]);
                CHECK(cellVoiceWriteToIPort(rin, (const void*)(uintptr_t)EA_BUF, (u32*)(uintptr_t)EA_SIZE) == CELL_OK, "Write");
                CHECK(vm_read32(EA_SIZE) == (u32)lens[next], "Write took %u", vm_read32(EA_SIZE));
            }
        mix_pull(mix + got, MIX_RATE / 100); got += MIX_RATE / 100;
        if (voice_status() & VOICE_STATUS_HEARING) heard = 1;
        Sleep(10);                                       /* jitter buffer timing is wall clock */
    }
    double e = 0; int nz = 0;
    for (int i = 0; i < got; i++) { e += mix[i] * mix[i]; if (fabsf(mix[i]) > 0.01f) nz++; }
    double rms = sqrt(e / (nz ? nz : 1));
    int start = 0; while (start < got && fabsf(mix[start]) < 0.01f) start++;
    double ratio = start + 8000 <= got ? goertzel_ratio(mix + start + 1000, 6000, 440, MIX_RATE) : 0;
    printf("played: %.2f s of sound, rms %.3f (sent 0.212), %.0f%% of energy at 440 Hz\n", nz / (double)MIX_RATE, rms, ratio * 100);
    CHECK(nz > MIX_RATE * 9 / 10 && nz < MIX_RATE * 15 / 10, "played %d samples", nz);
    CHECK(rms > 0.12 && rms < 0.3, "level %.3f", rms);
    CHECK(ratio > 0.8, "440 Hz share %.2f", ratio);
    CHECK(heard, "status bit1 never set while playing");
    CHECK(!(voice_status() & VOICE_STATUS_HEARING), "status bit1 stuck");

    /* volume 0 -> silence; mode 0 -> neither send nor play */
    voice_cfg_volume(0);
    for (int i = 0; i < 4; i++) { vm_memcpy_to(EA_BUF, chunks[i], (size_t)lens[i]); vm_write32(EA_SIZE, (u32)lens[i]);
        cellVoiceWriteToIPort(rin, (const void*)(uintptr_t)EA_BUF, (u32*)(uintptr_t)EA_SIZE); }
    { float m2[4000]; mix_pull(m2, 4000); float pk = 0; for (int i = 0; i < 4000; i++) if (fabsf(m2[i]) > pk) pk = fabsf(m2[i]);
      CHECK(pk == 0.0f, "volume 0 still plays %.3f", pk); }
    voice_cfg_volume(100);
    voice_cfg_mode(0); voice_ptt(1);
    feed(0.5, 0.3, 440);
    CHECK(drain(out, chunks, lens, 256) == 0, "mode 0 but data sent");
    voice_ptt(0);
    feed(0.3, 0.0, 0);                                 /* flush the half-built loud frame */

    /* open mic: silence/quiet noise is not sent, speech-level tone is */
    voice_cfg_mode(2);
    feed(1.0, 0.002, 300);
    CHECK(drain(out, chunks, lens, 256) == 0, "open mic sent background noise");
    feed(0.5, 0.2, 500);
    n = drain(out, chunks, lens, 256);
    printf("open mic 0.5 s tone: %d chunks\n", n);
    CHECK(n >= 9, "open mic sent only %d chunks", n);
    feed(1.0, 0.0, 0);
    drain(out, chunks, lens, 256);

    /* muted mic port */
    cellVoiceSetMuteFlag(mic, 1);
    feed(0.5, 0.2, 500);
    CHECK(drain(out, chunks, lens, 256) == 0, "muted mic sent");
    cellVoiceSetMuteFlag(mic, 0);

    /* party hooks: game voice stopped, party on */
    CHECK(cellVoiceStop() == CELL_OK, "Stop");
    voice_party_enable(1);
    feed(0.5, 0.2, 500);
    uint8_t pf[128]; int pn = 0, pl;
    while ((pl = voice_party_pull(pf, 128)) > 0) { pn++; voice_party_push(42, pf, pl); }
    CHECK(pn >= 9, "party frames %d", pn);
    { float m3[MIX_RATE]; mix_pull(m3, MIX_RATE); int nz3 = 0; for (int i = 0; i < MIX_RATE; i++) if (fabsf(m3[i]) > 0.01f) nz3++;
      CHECK(nz3 > MIX_RATE / 3, "party stream not played (%d)", nz3); }
    voice_party_enable(0);

    /* the game's shutdown (0x3F7000) */
    CHECK(cellVoiceDisconnectIPortFromOPort(mic, out) == CELL_OK, "Disconnect");
    CHECK(cellVoiceResetPort(out) == CELL_OK, "Reset");
    CHECK(cellVoiceDeletePort(out) == CELL_OK && cellVoiceDeletePort(mic) == CELL_OK &&
          cellVoiceDeletePort(spk) == CELL_OK && cellVoiceDeletePort(rin) == CELL_OK, "Delete");
    CHECK(cellVoiceDeletePort(out) != CELL_OK, "double delete accepted");
    CHECK(cellVoiceRemoveNotifyEventQueue(vm_read64(EA_KEY)) == CELL_OK, "RemoveNotifyEventQueue");
    CHECK(cellVoiceEnd() == CELL_OK, "End");
    CHECK(cellVoiceEnd() != CELL_OK, "double End accepted");

    if (fails) printf("test_voice: %d FAILED\n", fails);
    else       printf("test_voice: all passed\n");
    return fails ? 1 : 0;
}
