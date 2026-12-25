/*
 * mpnet (private kit for the GoW Ascension community-server prototype; design: ascension\host\mpnet\DESIGN.md)
 *
 *   PS3_MPNET=1                 online mode against OUR server (never Sony): NP status ONLINE, ticket, TSS,
 *                               EULA answered here; the game's sockets may reach only loopback + the server.
 *   PS3_MPNET_SERVER=host       the community server (default 127.0.0.1)
 *   PS3_MPNET_HTTP_PORT=n       its HTTP port (default 36101: /tss, /ticket)
 *   PS3_MPNET_SSL=1             keep the SAM client's SSL wrapper (default: off, source patch 1)
 *   PS3_MPNET_PARTY=<code>      private match: only players with the same code; with a server that has Ready /
 *                               Start (2026-12-02) the match starts when the leader presses Start
 *   The Online Pass licence check is never touched by this kit (host\mpnet\LICENCE.md).
 *
 * Functions here are named mpnet_* so gen_hle_nids.py does not register them as PRX exports.
 */
#ifndef PS3_MPNET_H
#define PS3_MPNET_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

int  mpnet_on(void);
int  mpnet_flag(int which);                 /* called from the private lifted sources */
void mpnet_init(void);                      /* once, from sceNpInit / cellNetCtlInit */
const char* mpnet_server_host(void);
/* HTTP GET from the server; returns body length (<= cap) or -1; *status = HTTP status. */
int  mpnet_http_get(const char* path, unsigned char* out, int cap, int* status);
/* 1 if the game may talk to this IPv4 address (network order) / resolve this name in mpnet mode. */
int  mpnet_ip_allowed(uint32_t ip_be);
int  mpnet_name_allowed(const char* name);
/* The ticket our server issued (fetched once); returns its size, 0 if none. */
int  mpnet_ticket(const unsigned char** data, uint64_t* acct);
void mpnet_log(const char* fmt, ...);
/* Peer endpoint from the server (/peer?id=); 0 = found (ip in host order). */
int  mpnet_peer_lookup(const char* online_id, uint32_t* ip, uint16_t* port);
void mpnet_udp_probe(uintptr_t host_fd);   /* internet play: tell the server this game socket's outside address */
/* relay (2026-11-13): wrap returns the wrapped length (> 0) and the server address in *via when this peer goes through
 * the relay, else 0; unwrap returns the payload length and the peer's address in *peer_from for a relayed packet,
 * -1 for any other packet, -2 for one to drop. Addresses are struct sockaddr_in. */
int  mpnet_p2p_wrap(const void* dst, const void* buf, int len, void* out, int cap, void* via);
int  mpnet_p2p_unwrap(const void* from, void* buf, int len, void* peer_from);
int  mpnet_server_is_loopback(void);
void mpnet_hmac_sha256(const void* key, size_t klen, const void* msg, size_t mlen, uint8_t out[32]);
void mpnet_hex(const uint8_t* b, size_t n, char* out);
/* leaderboards (2026-11-14): the game saved TUS data `slot` of title `comm` (bytes as written); sends the profile's
 * stats to the server in the background when signed in. */
void mpnet_tus_saved(const char* comm, int slot, const void* data, size_t len);
const char* mpnet_token(void);         /* 1 while the server is 127.x (or unknown) */
/* private match (2026-12-02): with a party code (PS3_MPNET_PARTY) on a server whose /hello says "start=1", every
 * member marks Ready and the leader (who made the code) presses Start. Polled on a thread of its own. */
typedef struct {
    int searching;                     /* this player searches in the party now (the panel shows) */
    int me_leader, me_ready, can_start;
    char leader[17];
    int n; char name[8][17]; int ready[8];   /* the party members who search now */
    char reason[64];                   /* why Start cannot work now (English, from the server's reason) */
    int automatic;                     /* an older game version is in the party: it starts by itself (no Start) */
    char msg[64];                      /* the answer to the last press, for 3 s */
    int msg_bad;                       /* that answer is a refusal */
    unsigned seq;                      /* changes whenever anything above changes */
} mpnet_party;
int  mpnet_party_on(void);             /* 1: online, a party code, and the server has Ready / Start */
int  mpnet_party_get(mpnet_party* out);   /* a copy of the latest state; returns out->searching */
void mpnet_party_press(int what);      /* 1 = Ready on / off, 2 = Start (leader); never waits */

/* text chat (2026-12-02): in the private party while searching, and in the match (server: /api/chat/send + poll, chat.py).
 * PS3_CHAT=0 starts with it off. Polled on a thread of its own; nothing here waits for the network. */
#define MPNET_CHAT_MAX 120                 /* letters (the server's limit) */
#define MPNET_CHAT_BYTES 240               /* UTF-8 bytes one sent line may have */
typedef struct {
    uint64_t id;                       /* the server's message id; 0 = a line from this game (a refusal) */
    char name[17];                     /* "" for a line from this game */
    char text[4 * MPNET_CHAT_MAX + 4]; /* UTF-8 as the server sent it */
    uint64_t t_ms;                     /* when it arrived (mp clock); 0 = history from before this party / match */
} mpnet_chat_line;
int  mpnet_chat_on(void);              /* 1: online, the server has chat and chat is on */
int  mpnet_chat_enabled(void);         /* the on / off setting (PS3_CHAT, the in-game menu) */
void mpnet_chat_enable(int on);
int  mpnet_chat_scope(void);           /* 0 none, 1 party, 2 match */
/* the newest `max` lines, oldest first; *seq changes whenever they change */
int  mpnet_chat_get(mpnet_chat_line* out, int max, unsigned* seq);
int  mpnet_chat_send(const char* text);   /* queues one line (UTF-8, <= 240 bytes kept); 0 = refused here */
uint64_t mpnet_now_ms(void);           /* the clock t_ms uses */

#ifdef __cplusplus
}
#endif
#endif
