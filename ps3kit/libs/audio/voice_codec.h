/*
 * ps3recomp - voice chat codec (header-only, no runtime dependencies)
 *
 * N-bit IMA-style ADPCM (2, 3 or 4 bits per sample) at 6, 8 or 16 kHz.
 * Every frame carries its own decoder state, so a lost or reordered frame
 * never corrupts the next one. All players run this same code, so the format
 * only has to agree with itself (the real PS3 libvoice codec is not needed).
 *
 * Frame = 6-byte header + payload (at most 122 bytes, so a frame always fits
 * the game's 128-byte voice chunk):
 *   [0] 0xA0 | rate_code << 2 | (bits - 2)    rate_code 0=8000 1=6000 2=16000
 *   [1] payload bytes
 *   [2] sequence number (wraps)
 *   [3] step index at frame start (0..88)
 *   [4..5] predictor at frame start, int16 little endian
 *   [6..] codes, LSB-first bit stream, `bits` per sample
 */
#ifndef PS3RECOMP_VOICE_CODEC_H
#define PS3RECOMP_VOICE_CODEC_H

#include <stdint.h>
#include <string.h>

#define VC_HDR          6
#define VC_PAYLOAD      120                    /* bytes per full frame */
#define VC_FRAME_MAX    (VC_HDR + 122)         /* 128 */
#define VC_MAX_SAMPLES  480                    /* 2-bit frame */

static const int16_t vc_steps[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
    253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
    11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767 };
static const int8_t vc_adj4[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
static const int8_t vc_adj3[4] = { -1, -1, 1, 2 };
static const int8_t vc_adj2[2] = { -1, 2 };

typedef struct { int pred; int index; uint8_t seq; } vc_state;

static inline int vc_rate_code(int rate) { return rate == 6000 ? 1 : rate == 16000 ? 2 : 0; }
static inline int vc_rate_of(int code)   { return code == 1 ? 6000 : code == 2 ? 16000 : code == 0 ? 8000 : 0; }
static inline int vc_frame_samples(int bits) { return VC_PAYLOAD * 8 / bits; }   /* 240 / 320 / 480 */

static inline const int8_t* vc_adj(int bits) { return bits == 4 ? vc_adj4 : bits == 3 ? vc_adj3 : vc_adj2; }

/* One quantiser step shared by encoder and decoder: magnitude code m in
 * [0, 2^(bits-1)) reconstructs to the centre of its bin, (2m+1)*step/2^(bits-1). */
static inline int vc_recon(int m, int step, int bits) { return ((2 * m + 1) * step) >> (bits - 1); }

static inline void vc_advance(int* pred, int* index, int code, int bits)
{
    const int half = 1 << (bits - 1);
    int m = code & (half - 1);
    int d = vc_recon(m, vc_steps[*index], bits);
    int p = (code & half) ? *pred - d : *pred + d;
    if (p > 32767) p = 32767; else if (p < -32768) p = -32768;
    *pred = p;
    int ix = *index + vc_adj(bits)[m];
    *index = ix < 0 ? 0 : ix > 88 ? 88 : ix;
}

/* Encode n samples (n <= vc_frame_samples(bits)) into one frame; returns bytes. */
static inline int vc_encode(vc_state* st, const int16_t* pcm, int n, int bits, int rate, uint8_t* out)
{
    if (bits < 2 || bits > 4) bits = 4;
    if (n > vc_frame_samples(bits)) n = vc_frame_samples(bits);
    const int half = 1 << (bits - 1);
    out[0] = (uint8_t)(0xA0 | (vc_rate_code(rate) << 2) | (bits - 2));
    out[2] = st->seq++;
    out[3] = (uint8_t)st->index;
    out[4] = (uint8_t)(st->pred & 0xFF);
    out[5] = (uint8_t)((st->pred >> 8) & 0xFF);
    uint8_t* p = out + VC_HDR;
    uint32_t acc = 0; int nb = 0, w = 0;
    for (int i = 0; i < n; i++) {
        int step = vc_steps[st->index];
        int d = pcm[i] - st->pred;
        int sign = d < 0;
        int mag = sign ? -d : d;
        int m = (mag << (bits - 1)) / (2 * step);
        if (m > half - 1) m = half - 1;
        int code = (sign ? half : 0) | m;
        vc_advance(&st->pred, &st->index, code, bits);
        acc |= (uint32_t)code << nb; nb += bits;
        while (nb >= 8) { p[w++] = (uint8_t)acc; acc >>= 8; nb -= 8; }
    }
    if (nb > 0) p[w++] = (uint8_t)acc;
    out[1] = (uint8_t)w;
    return VC_HDR + w;
}

/* Decode one frame at in[0..len). Returns samples written to out (<= cap),
 * *rate = its sample rate, *used = bytes consumed; 0 samples and *used = 0
 * on a malformed frame (caller drops the rest of the buffer). A truncated
 * payload decodes as many whole samples as it holds. */
static inline int vc_decode(const uint8_t* in, int len, int16_t* out, int cap, int* rate, int* used)
{
    *used = 0; *rate = 0;
    if (len < VC_HDR || (in[0] & 0xF0) != 0xA0) return 0;
    int bits = (in[0] & 3) + 2;
    int r = vc_rate_of((in[0] >> 2) & 3);
    if (bits > 4 || !r || in[3] > 88) return 0;
    int pay = in[1];
    if (pay > len - VC_HDR) pay = len - VC_HDR;
    int n = pay * 8 / bits;
    if (n > cap) n = cap;
    int pred = (int16_t)(in[4] | (in[5] << 8));
    int index = in[3];
    const uint8_t* p = in + VC_HDR;
    uint32_t acc = 0; int nb = 0, rd = 0;
    const int mask = (1 << bits) - 1;
    for (int i = 0; i < n; i++) {
        while (nb < bits) { acc |= (uint32_t)p[rd++] << nb; nb += 8; }
        int code = (int)(acc & (uint32_t)mask); acc >>= bits; nb -= bits;
        vc_advance(&pred, &index, code, bits);
        out[i] = (int16_t)pred;
    }
    *rate = r;
    *used = VC_HDR + pay;
    return n;
}

#endif /* PS3RECOMP_VOICE_CODEC_H */
