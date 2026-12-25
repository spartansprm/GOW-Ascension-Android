/*
 * ps3recomp - cellVoice HLE
 *
 * Voice chat: microphone capture, encoding, network voice ports, playback.
 * Implemented on the host with WASAPI (default microphone + default speaker)
 * and our own small ADPCM codec (voice_codec.h). All players run this same
 * code, so the codec only has to agree with itself.
 */

#ifndef PS3RECOMP_CELL_VOICE_H
#define PS3RECOMP_CELL_VOICE_H

#include "ps3emu/ps3types.h"
#include "ps3emu/error_codes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Error codes (firmware values) */
#define CELL_VOICE_ERROR_LIBVOICE_NOT_INIT     0x80310801
#define CELL_VOICE_ERROR_LIBVOICE_INITIALIZED  0x80310802
#define CELL_VOICE_ERROR_GENERAL               0x80310803
#define CELL_VOICE_ERROR_PORT_INVALID          0x80310804
#define CELL_VOICE_ERROR_ARGUMENT_INVALID      0x80310805
#define CELL_VOICE_ERROR_CONTAINER_INVALID     0x80310806
#define CELL_VOICE_ERROR_TOPOLOGY              0x80310807
#define CELL_VOICE_ERROR_RESOURCE_INSUFFICIENT 0x80310808
#define CELL_VOICE_ERROR_NOT_IMPLEMENTED       0x80310809
#define CELL_VOICE_ERROR_ADDRESS_INVALID       0x8031080A
#define CELL_VOICE_ERROR_SERVICE_DETACHED      0x8031080B
#define CELL_VOICE_ERROR_SERVICE_ATTACHED      0x8031080C
#define CELL_VOICE_ERROR_SERVICE_NOT_FOUND     0x8031080D
#define CELL_VOICE_ERROR_SHAREDMEMORY          0x8031080E
#define CELL_VOICE_ERROR_EVENT_QUEUE           0x8031080F
#define CELL_VOICE_ERROR_SERVICE_HANDLE        0x80310810
#define CELL_VOICE_ERROR_EVENT_DISPATCH        0x80310811
#define CELL_VOICE_ERROR_DEVICE_NOT_PRESENT    0x80310812

/* Older names kept for source compatibility */
#define CELL_VOICE_ERROR_NOT_INITIALIZED       CELL_VOICE_ERROR_LIBVOICE_NOT_INIT
#define CELL_VOICE_ERROR_ALREADY_INITIALIZED   CELL_VOICE_ERROR_LIBVOICE_INITIALIZED
#define CELL_VOICE_ERROR_INVALID_ARGUMENT      CELL_VOICE_ERROR_ARGUMENT_INVALID
#define CELL_VOICE_ERROR_PORT_NOT_FOUND        CELL_VOICE_ERROR_PORT_INVALID
#define CELL_VOICE_ERROR_OUT_OF_MEMORY         CELL_VOICE_ERROR_RESOURCE_INSUFFICIENT

/* Constants */
#define CELL_VOICE_PORT_MAX          16
#define CELL_VOICE_BITRATE_3850      3850
#define CELL_VOICE_BITRATE_4650      4650
#define CELL_VOICE_BITRATE_5700      5700
#define CELL_VOICE_BITRATE_7300      7300
#define CELL_VOICE_BITRATE_14400     14400
#define CELL_VOICE_BITRATE_16000     16000
#define CELL_VOICE_BITRATE_22533     22533

/* Port types (CellVoicePortType, firmware values) */
#define CELL_VOICE_PORT_IN_MIC        0
#define CELL_VOICE_PORT_IN_PCMAUDIO   1
#define CELL_VOICE_PORT_IN_VOICE      2
#define CELL_VOICE_PORT_OUT_PCMAUDIO  3
#define CELL_VOICE_PORT_OUT_VOICE     4
#define CELL_VOICE_PORT_OUT_SECONDARY 5

/* Port states */
#define CELL_VOICE_PORTSTATE_IDLE      0
#define CELL_VOICE_PORTSTATE_READY     1
#define CELL_VOICE_PORTSTATE_BUFFERING 2
#define CELL_VOICE_PORTSTATE_RUNNING   3

/* Types. Guest structs are big-endian and read field by field with
 * vm_read*; these host structs only document the layout. */
typedef u32 CellVoicePortId;

typedef struct CellVoiceInitParam {   /* 32 bytes */
    s32 eventMask;                    /* +0x00 */
    u32 version;                      /* +0x04 (100 = CELLVOICE_VERSION_100) */
    s32 appType;                      /* +0x08 */
    u8  reserved[20];
} CellVoiceInitParam;

typedef struct CellVoicePortParam {   /* 28 bytes */
    u32 portType;                     /* +0x00 */
    u16 threshold;                    /* +0x04 */
    u16 bMute;                        /* +0x06 */
    float volume;                     /* +0x08 */
    u32 u0;                           /* +0x0C voice.bitrate / pcmaudio.bufSize / device.playerId */
    u32 u1[3];                        /* +0x10 pcmaudio.format */
} CellVoicePortParam;

typedef struct CellVoiceBasePortInfo {  /* 24 bytes */
    s32 portType;                       /* +0x00 */
    u32 state;                          /* +0x04 */
    u16 numEdge;                        /* +0x08 */
    u16 pad;
    u32 pEdge;                          /* +0x0C */
    u32 numByte;                        /* +0x10 bytes readable (OUT) / writable (IN) */
    u32 frameSize;                      /* +0x14 */
} CellVoiceBasePortInfo;

typedef void (*CellVoiceEventCallback)(s32 event, void* arg);

/* Functions (pointer arguments are guest addresses) */
s32 cellVoiceInit(const CellVoiceInitParam* param);
s32 cellVoiceInitEx(const CellVoiceInitParam* param);
s32 cellVoiceEnd(void);

s32 cellVoiceCreateNotifyEventQueue(u32* id, u64* key);
s32 cellVoiceSetNotifyEventQueue(u64 key, u64 source);
s32 cellVoiceRemoveNotifyEventQueue(u64 key);

s32 cellVoiceCreatePort(CellVoicePortId* portId, const CellVoicePortParam* param);   /* firmware order: id out first (game 0x3F6D88) */
s32 cellVoiceDeletePort(CellVoicePortId portId);
s32 cellVoiceResetPort(CellVoicePortId portId);

s32 cellVoiceConnectIPortToOPort(CellVoicePortId inPortId, CellVoicePortId outPortId);
s32 cellVoiceDisconnectIPortFromOPort(CellVoicePortId inPortId, CellVoicePortId outPortId);

s32 cellVoiceStart(void);
s32 cellVoiceStartEx(const void* param);
s32 cellVoiceStop(void);

s32 cellVoiceSetNotifyEventType(u32 eventType, u32 enableFlag);
s32 cellVoiceSetMuteFlag(CellVoicePortId portId, u32 muteFlag);
s32 cellVoiceGetMuteFlag(CellVoicePortId portId, u16* muteFlag);
s32 cellVoiceSetVolume(CellVoicePortId portId, float volume);
s32 cellVoiceGetBitRate(CellVoicePortId portId, u32* bitrate);
s32 cellVoiceSetBitRate(CellVoicePortId portId, u32 bitrate);

s32 cellVoiceGetPortInfo(CellVoicePortId portId, CellVoiceBasePortInfo* info);
s32 cellVoiceWriteToIPort(CellVoicePortId portId, const void* data, u32* size);
s32 cellVoiceReadFromOPort(CellVoicePortId portId, void* data, u32* size);

s32 cellVoiceSetCallback(CellVoiceEventCallback callback, void* arg);

/* ---------------------------------------------------------------------------
 * Host API for the overlay/menu (TEXT part) -- thread safe, never blocks.
 * env defaults: PS3_VOICE_MODE (1), PS3_VOICE_VOLUME (100).
 * -------------------------------------------------------------------------*/
void voice_cfg_mode(int mode);      /* 0 off, 1 push-to-talk, 2 open mic */
void voice_cfg_volume(int pct);     /* 0..200 playback */
void voice_ptt(int down);           /* push-to-talk key state */
int  voice_status(void);            /* bit0 = my mic sending now, bit1 = someone else talking now, bit2 = no mic found */

#define VOICE_STATUS_SENDING  1
#define VOICE_STATUS_HEARING  2
#define VOICE_STATUS_NO_MIC   4

/* Party voice hooks for a future mpnet relay (pre-match, outside the game's
 * own voice ports). Not called by anything yet. While enabled the devices
 * run even without the game's voice; mic frames are queued for
 * voice_party_pull only while the game's own voice is not running. */
void voice_party_enable(int on);
int  voice_party_pull(unsigned char* out, int cap);                  /* one frame (<=128 B), 0 = none */
void voice_party_push(unsigned peer, const unsigned char* data, int len);

#ifdef __cplusplus
}
#endif

#endif /* PS3RECOMP_CELL_VOICE_H */
