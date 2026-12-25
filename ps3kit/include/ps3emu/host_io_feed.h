/*
 * gowa-android: host-fed input and audio (PS3RECOMP_IO_HOST)
 *
 * On Windows and desktop POSIX the runtime talks to XInput/WASAPI or SDL2 on
 * its own. On Android the platform layer (SDL3, touch controls, AAudio) lives
 * in the app, not in the runtime, so with PS3RECOMP_IO_HOST the runtime opens
 * no device itself:
 *
 *   - cellPad reads whatever the host last fed through ps3_pad_host_feed().
 *     Port 0 is reported connected from the start, neutral, so a title that
 *     waits for a pad keeps going before the touch layer is up.
 *   - cellAudio hands every mixed block to the sink the host installed with
 *     ps3_audio_host_set_sink(). With no sink, blocks are dropped at the real
 *     output rate (48 kHz), so the mixer, and the game's audio-paced waits,
 *     run at the same speed as with a device.
 *
 * Every function here is safe to call from any thread, before or after the
 * game has initialised cellPad / cellAudio.
 */
#ifndef PS3EMU_HOST_IO_FEED_H
#define PS3EMU_HOST_IO_FEED_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PS3_PAD_HOST_PORTS 4

/* One controller report. buttons uses the CELL_PAD_CTRL_* bit layout of
 * libs/input/cellPad.h: DIGITAL1 (SELECT, L3, R3, START, d-pad) in the low
 * byte, DIGITAL2 (L2, R2, L1, R1, triangle, circle, cross, square) in the
 * high byte, as PadHostState keeps it. Sticks are 0-255, centre 128; triggers and the
 * pressure values are 0-255. A report with connected = 0 unplugs the port. */
typedef struct ps3_pad_host_report {
    int32_t  connected;
    uint16_t buttons;
    uint8_t  lx, ly, rx, ry;
    uint8_t  l2, r2;
    /* Pressure of the face/shoulder buttons. 0 everywhere = derive them from
     * buttons (255 when pressed), which is what a touch layer wants. */
    uint8_t  press_right, press_left, press_up, press_down;
    uint8_t  press_triangle, press_circle, press_cross, press_square;
    uint8_t  press_l1, press_r1;
} ps3_pad_host_report;

/* Replace port's state. Returns 0, or -1 for a port out of range. */
int  ps3_pad_host_feed(int port, const ps3_pad_host_report* report);

/* The last vibration the title asked for on port (0-255 each), for the host
 * to play back. Returns 0, or -1 for a port out of range. */
int  ps3_pad_host_rumble(int port, uint8_t* large, uint8_t* small);

/* Audio sink: interleaved stereo float32 at 48 kHz, frames = stereo frames.
 * Called on the cellAudio mixer thread; must not block for long. */
typedef void (*ps3_audio_host_sink_fn)(const float* stereo, uint32_t frames, void* user);

/* queued_frames: frames the sink holds that have not been played yet, so the
 * mixer keeps about four blocks ahead of the device instead of running away.
 * NULL = assume real-time playback of everything delivered. */
typedef uint32_t (*ps3_audio_host_queued_fn)(void* user);

void ps3_audio_host_set_sink(ps3_audio_host_sink_fn sink,
                             ps3_audio_host_queued_fn queued, void* user);

#ifdef __cplusplus
}
#endif

#endif /* PS3EMU_HOST_IO_FEED_H */
