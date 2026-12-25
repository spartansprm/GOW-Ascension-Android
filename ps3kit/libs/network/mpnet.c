/*
 * mpnet: runtime side of the GoW Ascension community-server prototype (see mpnet.h).
 * Private kit only (work\ps3kit-mpnet); nothing here runs unless PS3_MPNET=1.
 */
#ifdef _WIN32
    #define _CRT_RAND_S
    #define WIN32_LEAN_AND_MEAN
    #include <winsock2.h>
    #include <ws2tcpip.h>
    typedef SOCKET mp_sock;
    #define MP_BAD INVALID_SOCKET
    #define mp_close closesocket
#else
    #include <sys/types.h>
    #include <sys/socket.h>
    #include <netinet/in.h>
    #include <netdb.h>
    #include <arpa/inet.h>
    #include <unistd.h>
    #include <fcntl.h>
    #include <sys/select.h>
    #include <sys/time.h>
    typedef int mp_sock;
    #define MP_BAD (-1)
    #define mp_close close
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdarg.h>
#include "mpnet.h"
#include "np_psnr.h"
#include "../../runtime/ppu/ppu_memory.h"

static int s_on = -1;

int mpnet_on(void)
{
    if (s_on < 0) {
        const char* e = getenv("PS3_MPNET"); s_on = (e && e[0] == '1') ? 1 : 0;
        /* Licence rule (host\mpnet\LICENCE.md): the offline patch passes the lobby gate (Online Pass included)
         * with one word; it must never be combined with the online path. */
        const char* p = getenv("PS3_PATCHES");
        if (s_on && p && strstr(p, "Offline Multiplayer (experimental)")) {   /* the gate patch only; "skip the tutorial" is allowed below */
            s_on = 0;
            printf("[mpnet] OFF: PS3_PATCHES names the Offline Multiplayer patch; online mode needs the game's own gate\n");
            fflush(stdout);
        }
        /* Fair play (2026-11-13): online, only visual/performance patches may be on. Every other patch (the
         * Cheat: ones, the offline ones, anything added later) turns online mode off. An allowlist, so a new
         * patch is refused until someone decides it is fair. */
        if (s_on && p && *p) {
            static const char* fair[] = { "Unlock FPS", "Disable Depth of Field", "Disable Motion Blur", "Disable MLAA",
                                          "Disable SPU MLAA - God of War: Ascension (01)",
                                          "Offline Multiplayer: skip the tutorial" /* 2026-12-02: lobby word only, not a gameplay change */ };
            char list[2048]; snprintf(list, sizeof list, "%s", p);
            for (char* it = strtok(list, "|"); it && s_on; it = strtok(NULL, "|")) {
                while (*it == ' ') it++;
                int ok = 0;
                for (size_t i = 0; i < sizeof fair / sizeof fair[0]; i++) if (!strcmp(it, fair[i])) ok = 1;
                if (!ok && *it) {
                    s_on = 0;
                    printf("[mpnet] OFF: the patch \"%s\" is not allowed online (only visual patches are)\n", it);
                    fflush(stdout);
                }
            }
        }
    }
    return s_on;
}

void mpnet_log(const char* fmt, ...)
{
    char b[1024];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    printf("[mpnet] %s\n", b); fflush(stdout);
}

static int env1(const char* n) { const char* e = getenv(n); return e && e[0] == '1'; }

int mpnet_flag(int which)
{
    static int said[8];
    int v = 0;
    if (mpnet_on()) {
        switch (which) {
            case 1: v = !env1("PS3_MPNET_SSL"); break;            /* SSL wrapper off */
            case 2: v = 1; break;                                 /* TSS plaintext */
            case 3: v = !env1("PS3_MPNET_REGION_SPLIT"); break;   /* EU + US play together (2026-11-17) */
        }
    }
    if (which > 0 && which < 8 && !said[which]) {
        said[which] = 1;
        static const char* names[] = { "", "SSL off (0x324798)", "TSS plaintext (0x3319BC)", "EU data value -> US (0x32760C)" };
        if (mpnet_on()) mpnet_log("source patch %d %s: %s", which, which < 4 ? names[which] : "?", v ? "ON" : "off");
    }
    return v;
}

const char* mpnet_server_host(void)
{
    static char host[128];
    if (!host[0]) {
        const char* e = getenv("PS3_MPNET_SERVER");
        snprintf(host, sizeof host, "%s", (e && *e) ? e : "127.0.0.1");
        char* c = strchr(host, ':'); if (c) *c = 0;
    }
    return host;
}

static int http_port(void)
{
    const char* e = getenv("PS3_MPNET_HTTP_PORT");
    return (e && atoi(e) > 0) ? atoi(e) : 36101;
}

static void net_up(void)
{
#ifdef _WIN32
    static int done; if (!done) { WSADATA w; WSAStartup(MAKEWORD(2, 2), &w); done = 1; }
#endif
}

static uint32_t s_server_ip;   /* network order, 0 = unresolved */

static uint32_t server_ip(void)
{
    if (!s_server_ip) {
        net_up();
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof hints); hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(mpnet_server_host(), NULL, &hints, &res) == 0 && res) {
            s_server_ip = ((struct sockaddr_in*)res->ai_addr)->sin_addr.s_addr;
            freeaddrinfo(res);
        }
    }
    return s_server_ip;
}

/* Peers the server named (mpnet_peer_lookup), network order. Two PCs (2026-11-13): the game may also talk to the
 * players our server matched it with; nobody else. */
static uint32_t s_peers[16];
static int s_npeers;
static uint64_t s_peer_seen[16];     /* when the server last named each one (2026-12-02: a full table replaces the oldest) */
static uint64_t mp_now_ms(void);

static int ip_private(uint32_t ip_be)
{
    const uint8_t* b = (const uint8_t*)&ip_be;
    return b[0] == 10 || (b[0] == 172 && (b[1] & 0xF0) == 16) || (b[0] == 192 && b[1] == 168);
}

int mpnet_ip_allowed(uint32_t ip_be)
{
    const uint8_t* b = (const uint8_t*)&ip_be;
    if (b[0] == 127) return 1;                       /* loopback */
    if (ip_be == 0) return 1;                        /* INADDR_ANY (bind) */
    uint32_t s = server_ip();
    if (s && ip_be == s) return 1;
    for (int i = 0; i < s_npeers; i++) if (s_peers[i] == ip_be) return 1;
    return 0;
}

/* The P2P socket stays pinned to 127.0.0.1 while the server itself is on loopback (one-PC tests). */
int mpnet_server_is_loopback(void)
{
    uint32_t s = server_ip();
    return !s || ((const uint8_t*)&s)[0] == 127;
}

int mpnet_name_allowed(const char* name)
{
    if (!name || !*name) return 0;
    if (!strcmp(name, "localhost")) return 1;
    if (!strcmp(name, mpnet_server_host())) return 1;
    int dots = 0; const char* p = name;
    for (; *p; p++) { if (*p == '.') dots++; else if (*p < '0' || *p > '9') break; }
    if (!*p && dots == 3) { uint32_t a = inet_addr(name); return mpnet_ip_allowed(a); }
    return 0;
}

static uint32_t s_local_ip;          /* network order; set by mpnet_http_get */
static char     s_udp_token[40];     /* from /hello: "ok <token> <udp port>" */
static unsigned s_udp_port;

/* the private-match thread's routine requests (one every 2 s) are not logged; failures still are */
#ifdef _WIN32
static volatile DWORD s_pt_tid;
static volatile DWORD s_chat_tid;      /* the text chat thread (2026-12-02): polls every 1.5 s, not logged either */
static int http_quiet(void)
{
    const DWORD me = GetCurrentThreadId();
    return (s_pt_tid && me == s_pt_tid) || (s_chat_tid && me == s_chat_tid);
}
#else
static int http_quiet(void) { return 0; }
#endif

#ifdef _WIN32
/* HTTPS (2026-11-14): PS3_MPNET_HTTPS=<name> (the launcher sets it for servers it knows have a certificate, e.g.
 * <ip-with-dashes>.sslip.io) sends every request of mpnet_http_get over HTTPS to that name, through Windows' own WinHTTP
 * (system certificate check; no fallback to plain HTTP). The game's own traffic (SAM, P2P) is unchanged. */
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

static void local_ip_toward_server(uint32_t ip)
{   /* this PC's address toward the server, for /hello's lan= (a UDP "connect" sends nothing) */
    mp_sock u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (u == MP_BAD) return;
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(36101); a.sin_addr.s_addr = ip;
    if (connect(u, (struct sockaddr*)&a, sizeof a) == 0) {
        struct sockaddr_in me; int ml = sizeof me;
        if (getsockname(u, (struct sockaddr*)&me, &ml) == 0) s_local_ip = me.sin_addr.s_addr;
    }
    mp_close(u);
}

static int https_get(const char* host, const char* path, unsigned char* out, int cap, int* status)
{
    wchar_t whost[256], wpath[1024];   /* 1024 (2026-12-02): a chat line is up to 360 bytes percent-encoded */
    if (!MultiByteToWideChar(CP_UTF8, 0, host, -1, whost, 256) || !MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 1024))
        return -1;
    int len = -1;
    HINTERNET h = WinHttpOpen(L"ps3kit-mpnet", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = h ? WinHttpConnect(h, whost, INTERNET_DEFAULT_HTTPS_PORT, 0) : NULL;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", wpath, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         WINHTTP_FLAG_SECURE) : NULL;
    if (h) WinHttpSetTimeouts(h, 3000, 3000, 4000, 4000);
    if (r && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(r, NULL)) {
        DWORD code = 0, sz = sizeof code;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &code, &sz, WINHTTP_NO_HEADER_INDEX);
        if (status) *status = (int)code;
        len = 0;
        for (;;) {
            DWORD got = 0;
            if (len >= cap || !WinHttpReadData(r, out + len, (DWORD)(cap - len), &got) || got == 0) break;
            len += (int)got;
        }
    } else {
        mpnet_log("https: request to %s failed (error %lu)", host, (unsigned long)GetLastError());
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (h) WinHttpCloseHandle(h);
    if (!http_quiet() || len < 0) mpnet_log("https GET %s -> %d, %d bytes", path, status ? *status : 0, len);
    return len;
}
#endif

int mpnet_http_get(const char* path, unsigned char* out, int cap, int* status)
{
    if (status) *status = 0;
    uint32_t ip = server_ip();
    if (!ip) { mpnet_log("http: cannot resolve server %s", mpnet_server_host()); return -1; }
    net_up();
#ifdef _WIN32
    {   const char* hs = getenv("PS3_MPNET_HTTPS");
        if (hs && *hs) {
            if (!s_local_ip) local_ip_toward_server(ip);
            return https_get(hs, path, out, cap, status);
        }
    }
#endif
    mp_sock s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == MP_BAD) return -1;
#ifdef _WIN32
    DWORD tmo = 4000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tmo, sizeof tmo);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tmo, sizeof tmo);
#else
    struct timeval tv = { 4, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#endif
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)http_port()); a.sin_addr.s_addr = ip;
    /* 2026-11-13 (laptop test): a server that does not answer froze the game ~21 s per attempt (the OS's own connect
     * retries) -> black screen. Connect without blocking and give up after 3 s. */
    int connected = 0;
#ifdef _WIN32
    { u_long nb = 1; ioctlsocket(s, FIONBIO, &nb); }
#else
    { int fl = fcntl(s, F_GETFL, 0); fcntl(s, F_SETFL, fl | O_NONBLOCK); }
#endif
    if (connect(s, (struct sockaddr*)&a, sizeof a) == 0) connected = 1;
    else {
        fd_set wf, ef; FD_ZERO(&wf); FD_ZERO(&ef); FD_SET(s, &wf); FD_SET(s, &ef);
        struct timeval ct = { 3, 0 };
        if (select((int)s + 1, NULL, &wf, &ef, &ct) > 0 && FD_ISSET(s, &wf) && !FD_ISSET(s, &ef)) {
            int err = 0; socklen_t el = sizeof err;
            getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&err, &el);
            connected = (err == 0);
        }
    }
#ifdef _WIN32
    { u_long nb = 0; ioctlsocket(s, FIONBIO, &nb); }
#else
    { int fl = fcntl(s, F_GETFL, 0); fcntl(s, F_SETFL, fl & ~O_NONBLOCK); }
#endif
    if (!connected) {
        mpnet_log("http: connect %s:%d failed", mpnet_server_host(), http_port());
        mp_close(s); return -1;
    }
    {   /* internet play (2026-11-13): this PC's home-network address toward the server, sent in /hello (lan=) */
        struct sockaddr_in me; socklen_t ml = sizeof me;
        if (getsockname(s, (struct sockaddr*)&me, &ml) == 0) s_local_ip = me.sin_addr.s_addr;
    }
    char req[1200];   /* 1200 (2026-12-02): chat lines make longer paths */
    int n = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: ps3kit-mpnet\r\n\r\n",
                     path, mpnet_server_host());
    if (n <= 0 || n >= (int)sizeof req) { mp_close(s); return -1; }
    if (send(s, req, n, 0) != n) { mp_close(s); return -1; }
    int bufcap = cap + 4096, got = 0;
    char* buf = (char*)malloc((size_t)bufcap);
    if (!buf) { mp_close(s); return -1; }
    for (;;) {
        int r = recv(s, buf + got, bufcap - got, 0);
        if (r <= 0) break;
        got += r;
        if (got >= bufcap) break;
    }
    mp_close(s);
    int body = -1;
    for (int i = 0; i + 3 < got; i++)
        if (buf[i] == '\r' && buf[i+1] == '\n' && buf[i+2] == '\r' && buf[i+3] == '\n') { body = i + 4; break; }
    int st = 0;
    if (got > 12 && !strncmp(buf, "HTTP/1.", 7)) st = atoi(buf + 9);
    if (status) *status = st;
    int len = -1;
    if (body >= 0) {
        len = got - body;
        if (len > cap) len = cap;
        memcpy(out, buf + body, (size_t)len);
    }
    free(buf);
    if (!http_quiet() || st != 200) mpnet_log("http GET %s -> %d, %d bytes", path, st, len);
    return len;
}

/* ---- ticket ------------------------------------------------------------------------------------------- */
static unsigned char s_ticket[512];
static int s_ticket_len;
static uint64_t s_acct;
static int s_signed;      /* 1 once the server signed our ticket (leaderboards, 2026-11-14) */

static uint64_t fnv1a64(const char* s)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    for (; *s; s++) { h ^= (unsigned char)*s; h *= 0x100000001b3ULL; }
    return h;
}

/* Stage 0 (2026-11-10): the ticket is made HERE, never fetched (the client only checks that the SAM server
 * echoes the account id it sent). Layout (ours, unsigned, 64 bytes): "MPN1", u32 version 1 (BE), u64 account (BE),
 * char online_id[32], zero pad. Account = FNV-1a-64(online id) with the top bit clear (never 0). A later stage
 * moves issuing to the server (authenticated HELLO, signed, short expiry: review finding "tickets"). */
/* The player's secret token for the community server (2026-11-13 accounts): 32 hex chars made once and kept in
 * PS3_MPNET_TOKEN_FILE, else <PS3_HDD0_ROOT>\..\mpnet-token.txt, else mpnet-token.txt. The server stores only a hash;
 * the first sign-in with a free name registers it to this token. */
const char* mpnet_token(void)
{
    static char tok[65];
    if (tok[0]) return tok;
    char path[600];
    const char* e = getenv("PS3_MPNET_TOKEN_FILE");
    const char* h = getenv("PS3_HDD0_ROOT");
    if (e && *e) snprintf(path, sizeof path, "%s", e);
    else if (h && *h) snprintf(path, sizeof path, "%s\\..\\mpnet-token.txt", h);
    else snprintf(path, sizeof path, "mpnet-token.txt");
    FILE* f = fopen(path, "rb");
    if (f) {
        size_t n = fread(tok, 1, 64, f); fclose(f);
        tok[n] = 0;
        while (n && (unsigned char)tok[n - 1] <= ' ') tok[--n] = 0;   /* trailing newline / spaces */
        int ok = n >= 32;
        for (size_t i = 0; i < n; i++) if (!strchr("0123456789abcdefABCDEF", tok[i])) ok = 0;
        if (ok) return tok;
        mpnet_log("token file %s is not valid: making a new token", path);
    }
    unsigned char r[16];
#ifdef _WIN32
    for (int i = 0; i < 16; i += 4) { unsigned int v = 0; rand_s(&v); memcpy(r + i, &v, 4); }
#else
    FILE* u = fopen("/dev/urandom", "rb"); if (u) { fread(r, 1, 16, u); fclose(u); }
#endif
    for (int i = 0; i < 16; i++) snprintf(tok + 2 * i, 3, "%02x", r[i]);
    f = fopen(path, "wb");
    if (f) { fputs(tok, f); fclose(f); mpnet_log("new player token written to %s", path); }
    else mpnet_log("cannot write the token file %s (the name stays bound to this session's token)", path);
    return tok;
}

/* The account key the server knows us by (2026-11-13 challenge sign-in): K = HMAC-SHA256(token, "gowa-acct:" + name in
 * lower case), as 64 hex chars. The token itself never leaves this PC. */
static void account_key(const char* name, uint8_t k[32], char khex[65])
{
    char msg[64]; int n = snprintf(msg, sizeof msg, "gowa-acct:%s", name);
    for (int i = 10; i < n; i++) if (msg[i] >= 'A' && msg[i] <= 'Z') msg[i] = (char)(msg[i] + 32);
    const char* t = mpnet_token();
    mpnet_hmac_sha256(t, strlen(t), msg, (size_t)n, k);
    mpnet_hex(k, 32, khex);
}

/* "&nonce=..&proof=.." for a fresh server challenge, or "" if the server gives none. */
static void challenge_args(const char* name, char* out, size_t cap)
{
    unsigned char body[80]; int st = 0;
    out[0] = 0;
    int n = mpnet_http_get("/nonce", body, (int)sizeof body - 1, &st);
    if (st != 200 || n < 16 || n > 64) return;
    body[n] = 0;
    uint8_t k[32], pr[32]; char khex[65], phex[65], msg[120];
    account_key(name, k, khex);
    int m = snprintf(msg, sizeof msg, "%s:%s", (char*)body, name);
    for (int i = n + 1; i < m; i++) if (msg[i] >= 'A' && msg[i] <= 'Z') msg[i] = (char)(msg[i] + 32);
    mpnet_hmac_sha256(k, 32, msg, (size_t)m, pr);
    mpnet_hex(pr, 32, phex);
    snprintf(out, cap, "&nonce=%s&proof=%s", (char*)body, phex);
}

int mpnet_ticket(const unsigned char** data, uint64_t* acct)
{
    if (!s_ticket_len) {
        const char* id = np_psnr_online_id();
        /* a ticket signed by the server: challenge sign-in; a free name is registered once with K (reg=);
         * servers with accounts off answer 404 and the old local ticket is used */
        char path[400], ch[200]; int st = 0, n;
        challenge_args(id, ch, sizeof ch);
        snprintf(path, sizeof path, "/ticket?id=%s%s", id, ch[0] ? ch : "&nonce=x&proof=x");
        n = mpnet_http_get(path, s_ticket, (int)sizeof s_ticket, &st);
        if (st == 403 && n > 0 && n < 40 && !memcmp(s_ticket, "unknown name", 12)) {
            uint8_t k[32]; char khex[65];
            account_key(id, k, khex);
            snprintf(path, sizeof path, "/ticket?id=%s&reg=%s", id, khex);
            n = mpnet_http_get(path, s_ticket, (int)sizeof s_ticket, &st);
            if (st == 200) mpnet_log("name \"%s\" registered on the server (first sign-in)", id);
        }
        if (st == 200 && n == 64 && !memcmp(s_ticket, "MPN1", 4)) {
            s_acct = 0;
            for (int i = 0; i < 8; i++) s_acct = (s_acct << 8) | s_ticket[8 + i];
            s_ticket_len = 64;
            s_signed = 1;
            mpnet_log("ticket for \"%s\": 64 bytes signed by the server, account %llu", id, (unsigned long long)s_acct);
            goto have;
        }
        if (st == 403) {
            mpnet_log("the server refused the name \"%s\" (taken by another player or banned): no ticket", id);
            memset(s_ticket, 0, sizeof s_ticket);
            s_acct = 0;
            s_ticket_len = 64;   /* an empty ticket: the server answers the sign-in with "failed" */
            goto have;
        }
        memset(s_ticket, 0, sizeof s_ticket);
        memcpy(s_ticket, "MPN1", 4);
        s_ticket[7] = 1;
        s_acct = fnv1a64(id) & 0x7FFFFFFFFFFFFFFFULL;
        if (!s_acct) s_acct = 1;
        for (int i = 0; i < 8; i++) s_ticket[8 + i] = (unsigned char)(s_acct >> (56 - 8 * i));
        snprintf((char*)s_ticket + 16, 32, "%s", id);
        s_ticket_len = 64;
        mpnet_log("ticket for \"%s\": %d bytes (made locally), account %llu", id, s_ticket_len,
                  (unsigned long long)s_acct);
    }
have:
    if (data) *data = s_ticket;
    if (acct) *acct = s_acct;
    return s_ticket_len;
}

/* ---- leaderboards (2026-11-14) ------------------------------------------------------------------------------
 * The game has no leaderboard screen and never calls sceNpScore (host\mpnet\NOTES.md 2026-11-14). Its multiplayer
 * stats are in the TUS profile it saves (data slot 1, JSON "profile.scores": [{"name": .., "score": ..}, ..]).
 * After such a save, a few of those counters go to our server (/api/report, challenge sign-in like /hello), on a
 * thread of their own so the game never waits for the network. Only with a server-signed ticket (signed-in account);
 * at most one report per 35 s (the newest one waits); the same numbers twice are not sent again. The game's data
 * and behaviour are unchanged: this only reads the bytes the game already wrote. PS3_MPNET_LB=0 turns it off. */
static const char* const k_lb_stats[] = { "XP", "Favor", "PlayerKill", "Death", "DeathByPlayer", "Assist", "GameOver",
                                          "TeamVictory", "FFA1stPlace", "WinsTFR", "WinsCTF", "WinsHun", "AIKill",
                                          "Waves", "GoldWave", "FlagCapture", "KillStreak10" };

/* "XP:800,Favor:590,..." from the profile JSON (any whitespace; keys in any order inside each score object). */
static int lb_extract(const char* js, size_t len, char* out, size_t cap)
{
    const char* end = js + len;
    const char* p = NULL;
    for (const char* q = js; q + 8 <= end; q++) if (!memcmp(q, "\"scores\"", 8)) { p = q + 8; break; }
    if (!p) return 0;
    while (p < end && *p != '[') p++;
    size_t o = 0; out[0] = 0;
    int n = 0;
    while (p < end && *p != ']') {
        while (p < end && *p != '{' && *p != ']') p++;
        if (p >= end || *p == ']') break;
        const char* ob = p; int depth = 0;
        const char* oe = p;
        for (; oe < end; oe++) { if (*oe == '{') depth++; else if (*oe == '}' && --depth == 0) break; }
        if (oe >= end) break;
        char name[32] = ""; long long val = -1;
        for (const char* k = ob; k < oe; k++) {
            if (k + 6 <= oe && !memcmp(k, "\"name\"", 6)) {
                const char* v = k + 6; while (v < oe && (*v == ' ' || *v == ':' || *v == '\t' || *v == '\r' || *v == '\n')) v++;
                if (v < oe && *v == '"') { v++; size_t i = 0; while (v < oe && *v != '"' && i < sizeof name - 1) name[i++] = *v++; name[i] = 0; }
            } else if (k + 7 <= oe && !memcmp(k, "\"score\"", 7)) {
                const char* v = k + 7; while (v < oe && (*v == ' ' || *v == ':' || *v == '\t' || *v == '\r' || *v == '\n')) v++;
                if (v < oe && *v >= '0' && *v <= '9') { val = 0; while (v < oe && *v >= '0' && *v <= '9' && val < 100000000000LL) val = val * 10 + (*v++ - '0'); }
            }
        }
        p = oe + 1;
        if (!name[0] || val < 0) continue;
        for (size_t i = 0; i < sizeof k_lb_stats / sizeof k_lb_stats[0]; i++)
            if (!strcmp(name, k_lb_stats[i]) && o + strlen(name) + 24 < cap) {
                o += (size_t)snprintf(out + o, cap - o, "%s%s:%lld", n ? "," : "", name, val);
                n++;
                break;
            }
    }
    return n;
}

static char s_lb_pending[400], s_lb_sent[400];
static volatile long s_lb_busy;
static time_t s_lb_last;

static void lb_send(const char* stats)
{
    const char* id = np_psnr_online_id();
    char ch[200], path[700]; unsigned char body[128]; int st = 0;
    challenge_args(id, ch, sizeof ch);
    if (!ch[0]) { mpnet_log("leaderboard: no sign-in challenge from the server; stats not sent"); return; }
    snprintf(path, sizeof path, "/api/report?id=%s%s&s=%s", id, ch, stats);
    int n = mpnet_http_get(path, body, (int)sizeof body - 1, &st);
    if (n < 0) n = 0;
    body[n] = 0;
    while (n && (body[n - 1] == '\n' || body[n - 1] == '\r')) body[--n] = 0;
    mpnet_log("leaderboard: stats sent (%s) -> %d %s", stats, st, (char*)body);
}

#ifdef _WIN32
static SRWLOCK s_lb_lock = SRWLOCK_INIT;
static DWORD WINAPI lb_thread(LPVOID unused)
{
    (void)unused;
    for (;;) {
        char now_stats[400];
        AcquireSRWLockExclusive(&s_lb_lock);
        snprintf(now_stats, sizeof now_stats, "%s", s_lb_pending);
        int same = !strcmp(now_stats, s_lb_sent);
        if (same) { InterlockedExchange(&s_lb_busy, 0); ReleaseSRWLockExclusive(&s_lb_lock); return 0; }
        ReleaseSRWLockExclusive(&s_lb_lock);
        time_t t = time(NULL);
        if (s_lb_last && t - s_lb_last < 35) { Sleep((DWORD)(35 - (t - s_lb_last)) * 1000); continue; }
        s_lb_last = time(NULL);
        lb_send(now_stats);
        AcquireSRWLockExclusive(&s_lb_lock);
        snprintf(s_lb_sent, sizeof s_lb_sent, "%s", now_stats);
        ReleaseSRWLockExclusive(&s_lb_lock);
    }
}
#endif

void mpnet_tus_saved(const char* comm, int slot, const void* data, size_t len)
{
    if (!mpnet_on() || slot != 1 || !comm || strncmp(comm, "NPWR00802", 9) || !data || !len) return;
    { const char* e = getenv("PS3_MPNET_LB"); if (e && e[0] == '0') return; }
    if (!s_signed) { mpnet_log("leaderboard: not signed in with a server-signed ticket; stats not sent"); return; }
    char stats[400];
    if (!lb_extract((const char*)data, len, stats, sizeof stats)) {
        mpnet_log("leaderboard: no known stats in the saved profile (%u bytes)", (unsigned)len);
        return;
    }
#ifdef _WIN32
    AcquireSRWLockExclusive(&s_lb_lock);
    snprintf(s_lb_pending, sizeof s_lb_pending, "%s", stats);
    int start = !strcmp(stats, s_lb_sent) ? 0 : InterlockedExchange(&s_lb_busy, 1) == 0;
    ReleaseSRWLockExclusive(&s_lb_lock);
    if (start) {
        HANDLE h = CreateThread(NULL, 0, lb_thread, NULL, 0, NULL);
        if (h) CloseHandle(h); else InterlockedExchange(&s_lb_busy, 0);
    }
#else
    if (strcmp(stats, s_lb_sent)) { lb_send(stats); snprintf(s_lb_sent, sizeof s_lb_sent, "%s", stats); }
#endif
}

/* ---- private match: Ready / Start (2026-12-02) ------------------------------------------------------------------
 * With a party code on a server whose /hello answered "start=1" (such a server never starts the party's match by
 * itself once every member said caps=ready), every member marks Ready and the leader (who made the code) presses
 * Start. A thread of its own asks the server: /api/presence every 5 s until this player searches, then the signed
 * /api/party/state every 2 s (party_parse); the presses (/api/party/ready?on=, /api/party/start: "ok .." or
 * "no <reason>" before the state) go out on the same thread, so the game
 * never waits. A server without "start=1" matches the party by itself as before and nothing here runs. */
static int s_srv_ready;                  /* /hello said "start=1" */
static char s_party_code[16];            /* A-Z 0-9, from PS3_MPNET_PARTY */

int mpnet_party_on(void) { return s_srv_ready && s_party_code[0] && mpnet_on(); }

#ifdef _WIN32
static SRWLOCK s_pt_lock = SRWLOCK_INIT;
static mpnet_party s_pt;                 /* the latest state (under s_pt_lock) */
static uint64_t s_pt_msg_until;          /* when s_pt.msg goes away */
static volatile long s_pt_req;           /* 1 Ready on / off, 2 Start: the newest press */
static HANDLE s_pt_ev;

static void party_msg(const char* text, int bad)   /* under s_pt_lock */
{
    snprintf(s_pt.msg, sizeof s_pt.msg, "%s", text);
    s_pt.msg_bad = bad;
    s_pt_msg_until = mp_now_ms() + 3000;
    s_pt.seq++;
}

/* the server's reason -> one English line the panel translates (rsx_ingame_menu.h). Takes the short code ("not all
 * ready", "need 3", words joined by _ or not) and gowa_server.py's reason_text sentences alike. */
static void party_reason(const char* code, char* out, size_t cap)
{
    static const char* const k[][3] = {   /* code, the server's sentence, what is shown */
        { "not all ready", "Waiting for everyone to be ready", "Waiting for everyone to be ready" },
        { "not leader", "Waiting for the leader to start the match", "Waiting for the leader to start the match" },
        { "leader not searching", "The leader is not searching yet", "The leader is not searching" },
        { "not searching", "You are not searching in the party", "Search for a match first" },
        { "modes differ", "Players picked different modes", "The players picked different modes" },
        { "automatic", "Starts by itself (a player has an older version)", "An older game version is in the party: it starts by itself" },
        { "wait", "Wait a moment", "Wait a moment" },
        { "no party", "Not in a private party", "Not in a private party" },
    };
    char r[96]; size_t i = 0;
    for (; code[i] && i < sizeof r - 1; i++) r[i] = code[i] == '_' ? ' ' : code[i];
    r[i] = 0;
    int n = 0;
    if (!r[0] || !strcmp(r, "ok") || !strcmp(r, "-")) { out[0] = 0; return; }
    if (sscanf(r, "need %d", &n) == 1 || sscanf(r, "Need %d players", &n) == 1) { snprintf(out, cap, "Need %d players", n); return; }
    if (sscanf(r, "max %d", &n) == 1 || sscanf(r, "Too many players (at most %d)", &n) == 1) {
        snprintf(out, cap, "Too many players (max %d)", n); return; }
    for (size_t j = 0; j < sizeof k / sizeof k[0]; j++)
        if (!_stricmp(r, k[j][0]) || !_stricmp(r, k[j][1])) { snprintf(out, cap, "%s", k[j][2]); return; }
    snprintf(out, cap, "%s", r);
}

/* the server's state (gowa_server.py party_text): "party=", "leader=", "me_leader=0|1", "can_start=0|1",
 * "reason=<text>" (one per line, or on one line before " mode="), then "member=<name> ready=0|1 [searching=0|1]" per
 * member. p gets the members who search now; p->searching = this player is one of them (the panel shows). */
static void party_parse(char* body, mpnet_party* p)
{
    const char* me = np_psnr_online_id();
    for (char* line = body; line && *line; ) {
        char* nl = strchr(line, '\n');
        if (nl) *nl = 0;
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\r' || line[len - 1] == ' ')) line[--len] = 0;
        if (!strncmp(line, "member=", 7)) {
            char nm[17] = ""; int r = 0, srch = 1;
            const char* q = strstr(line, " ready=");
            if (q) r = atoi(q + 7);
            if ((q = strstr(line, " searching=")) != NULL) srch = atoi(q + 11);
            if (sscanf(line + 7, "%16s", nm) == 1 && srch == 1) {
                if (!_stricmp(nm, me)) { p->searching = 1; p->me_ready = r == 1; }
                if (p->n < 8) { snprintf(p->name[p->n], sizeof p->name[0], "%s", nm); p->ready[p->n] = r == 1; p->n++; }
            }
        } else {
            /* reason= may hold spaces: up to " mode=" (one-line form) or the line's end */
            char* rs = !strncmp(line, "reason=", 7) ? line : strstr(line, " reason=");
            if (rs) {
                char* v = rs + (*rs == ' ' ? 8 : 7);
                char* e = strstr(v, " mode=");
                char keep = 0;
                if (e) { keep = *e; *e = 0; }
                party_reason(v, p->reason, sizeof p->reason);
                p->automatic = !strcmp(p->reason, "An older game version is in the party: it starts by itself");
                if (e) *e = keep;
                if (rs == line) { line = nl ? nl + 1 : NULL; continue; }
                *rs = 0;   /* the words before it */
            }
            char* ctx = NULL;
            for (char* w = strtok_s(line, " ", &ctx); w; w = strtok_s(NULL, " ", &ctx)) {
                if (!strncmp(w, "leader=", 7)) snprintf(p->leader, sizeof p->leader, "%s", strcmp(w + 7, "-") ? w + 7 : "");
                else if (!strncmp(w, "me_leader=", 10)) p->me_leader = atoi(w + 10) == 1;
                else if (!strncmp(w, "can_start=", 10)) p->can_start = atoi(w + 10) == 1;
            }
        }
        line = nl ? nl + 1 : NULL;
    }
}

/* one signed request on this thread: /api/party/<what>?id=<me>&nonce=..&proof=..&party=<code><extra> */
static int party_get(const char* what, const char* extra, char* out, int cap, int* st)
{
    const char* id = np_psnr_online_id();
    char ch[200], path[420];
    challenge_args(id, ch, sizeof ch);
    snprintf(path, sizeof path, "/api/party/%s?id=%s%s&party=%s%s", what, id, ch, s_party_code, extra);
    int n = mpnet_http_get(path, (unsigned char*)out, cap - 1, st);
    if (n < 0) { out[0] = 0; return -1; }
    out[n] = 0;
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) out[--n] = 0;
    return n;
}

static void party_send(long what)
{
    static char body[2048];   /* this thread only */
    char extra[16] = "", text[64]; int st = 0, bad = 1;
    AcquireSRWLockShared(&s_pt_lock);
    const int on = !s_pt.me_ready;
    ReleaseSRWLockShared(&s_pt_lock);
    if (what == 1) snprintf(extra, sizeof extra, "&on=%d", on);
    const int n = party_get(what == 1 ? "ready" : "start", extra, body, (int)sizeof body, &st);
    /* 200: "ok [<mode> <players>]" (or, Ready, the state alone) then the state; a refusal is "err <text>" or
     * "no <reason>". Else the server's one-line refusal (403 sign-in, 429 too many). */
    char* nl = n > 0 ? strchr(body, '\n') : NULL;
    if (nl) *nl = 0;
    if (nl && nl > body && nl[-1] == '\r') nl[-1] = 0;
    if (st == 200 && !strncmp(body, "err ", 4)) party_reason(body + 4, text, sizeof text);
    else if (st == 200 && !strncmp(body, "no ", 3)) party_reason(body + 3, text, sizeof text);
    else if (st == 200 && what == 1) {
        snprintf(text, sizeof text, "%s", on ? "You are ready" : "You are not ready"); bad = 0;
    } else if (st == 200 && !strncmp(body, "ok", 2)) {
        snprintf(text, sizeof text, "Starting the match..."); bad = 0;
    } else snprintf(text, sizeof text, "%s", n < 0 ? "The server did not answer" : "The server refused it");
    mpnet_log("private match: %s%s -> %d %s", what == 1 ? "ready" : "start", extra, st, n > 0 ? body : "");
    AcquireSRWLockExclusive(&s_pt_lock);
    if (what == 1 && !bad) s_pt.me_ready = on;   /* shown at once; the next state confirms it */
    party_msg(text, bad);
    ReleaseSRWLockExclusive(&s_pt_lock);
}

static DWORD WINAPI party_thread(LPVOID unused)
{
    (void)unused;
    s_pt_tid = GetCurrentThreadId();
    static char body[2048];
    int searching = 0, fails = 0, said_missing = 0;
    for (;;) {
        WaitForSingleObject(s_pt_ev, fails > 2 ? 15000 : searching ? 2000 : 5000);
        const long req = InterlockedExchange(&s_pt_req, 0);
        if (req) party_send(req);
        int st = 0;
        if (!searching) {   /* not signed: is this player searching at all? */
            char path[80];
            snprintf(path, sizeof path, "/api/presence?id=%s", np_psnr_online_id());
            const int n = mpnet_http_get(path, (unsigned char*)body, (int)sizeof body - 1, &st);
            if (n < 0 || st != 200) { fails++; continue; }
            fails = 0; body[n] = 0;
            if (!strstr(body, "\"state\": \"searching\"")) continue;
        }
        mpnet_party q; memset(&q, 0, sizeof q);
        const int n = party_get("state", "", body, (int)sizeof body, &st);
        if (n >= 0 && st == 200) { fails = 0; party_parse(body, &q); }
        else fails++;
        if (!q.searching && !searching && st == 200 && !said_missing++)
            mpnet_log("private match: searching, but the server's party state does not list this player");
        if (q.searching != searching)
            mpnet_log("private match: %s", q.searching ? "searching in the party (Ready / Start shown)" : "no longer searching in the party");
        searching = q.searching;
        AcquireSRWLockExclusive(&s_pt_lock);
        memcpy(q.msg, s_pt.msg, sizeof q.msg); q.msg_bad = s_pt.msg_bad; q.seq = s_pt.seq;
        if (memcmp(&q, &s_pt, sizeof q)) {
            int nr = 0; for (int i = 0; i < q.n; i++) nr += q.ready[i];
            if (q.searching)
                mpnet_log("private match: leader %s%s, %d of %d ready, start %s%s%s", q.leader, q.me_leader ? " (this player)" : "",
                          nr, q.n, q.can_start ? "possible" : "not yet", q.reason[0] ? ": " : "", q.reason);
            q.seq++;
            s_pt = q;
        }
        ReleaseSRWLockExclusive(&s_pt_lock);
    }
}

int mpnet_party_get(mpnet_party* out)
{
    memset(out, 0, sizeof *out);
    if (!mpnet_party_on()) return 0;
    AcquireSRWLockExclusive(&s_pt_lock);
    if (s_pt.msg[0] && mp_now_ms() >= s_pt_msg_until) { s_pt.msg[0] = 0; s_pt.msg_bad = 0; s_pt.seq++; }
    *out = s_pt;
    ReleaseSRWLockExclusive(&s_pt_lock);
    return out->searching;
}

void mpnet_party_press(int what)
{
    if (!mpnet_party_on() || (what != 1 && what != 2)) return;
    AcquireSRWLockExclusive(&s_pt_lock);
    const char* local = !s_pt.searching ? "Search for a match first"
                      : what == 2 && !s_pt.me_leader ? "Only the leader can start the match" : NULL;
    if (local) party_msg(local, 1);
    ReleaseSRWLockExclusive(&s_pt_lock);
    if (local) return;
    InterlockedExchange(&s_pt_req, what);
    if (s_pt_ev) SetEvent(s_pt_ev);
}
#else
int mpnet_party_get(mpnet_party* out) { memset(out, 0, sizeof *out); return 0; }
void mpnet_party_press(int what) { (void)what; }
#endif

/* ---- text chat (2026-12-02, user request) ------------------------------------------------------------------------
 * In the private party while searching in it, and in the match. A thread of its own polls the signed
 * /api/chat/poll?after=<id> (gowa_server.py chat_api, chat.py): every 1.5 s while the server names a scope ("scope
 * party|match ..."), every 5 s while it says "scope none"; lines "msg <id> <name>: <text>". Sends are queued (at most
 * 4 waiting) and go out on the same thread (/api/chat/send?text=<percent-encoded>), so the game never waits. A server
 * without chat (404) stops the thread. PS3_CHAT=0 starts with chat off (the in-game menu turns it on / off). */
static volatile long s_chat_enabled = -1;    /* -1 = not read yet (PS3_CHAT), 0 off, 1 on */
static volatile long s_chat_srv;             /* 1 while the server answers chat */

static int chat_enabled(void)
{
    if (s_chat_enabled < 0) { const char* e = getenv("PS3_CHAT"); s_chat_enabled = (e && e[0] == '0') ? 0 : 1; }
    return (int)s_chat_enabled;
}
int  mpnet_chat_on(void) { return mpnet_on() && s_chat_srv && chat_enabled(); }
uint64_t mpnet_now_ms(void) { return mp_now_ms(); }
int  mpnet_chat_enabled(void) { return chat_enabled(); }

#ifdef _WIN32
#define CHAT_KEEP 8
#define CHAT_QUEUE 4
static SRWLOCK s_chat_lock = SRWLOCK_INIT;
static mpnet_chat_line s_chat[CHAT_KEEP];    /* oldest first, under s_chat_lock */
static int s_chat_n, s_chat_scope;
static unsigned s_chat_seq;
static char s_chat_q[CHAT_QUEUE][MPNET_CHAT_BYTES + 1];
static int s_chat_qn;
static HANDLE s_chat_ev;

static void chat_add(uint64_t id, const char* name, const char* text, uint64_t t)   /* under s_chat_lock */
{
    if (s_chat_n == CHAT_KEEP) { memmove(s_chat, s_chat + 1, sizeof s_chat[0] * (CHAT_KEEP - 1)); s_chat_n--; }
    mpnet_chat_line* l = &s_chat[s_chat_n++];
    memset(l, 0, sizeof *l);
    l->id = id; l->t_ms = t;
    snprintf(l->name, sizeof l->name, "%s", name);
    snprintf(l->text, sizeof l->text, "%s", text);
    s_chat_seq++;
}

static void chat_system(const char* text)   /* a line from this game itself (a refusal): no name */
{
    AcquireSRWLockExclusive(&s_chat_lock);
    chat_add(0, "", text, mp_now_ms());
    ReleaseSRWLockExclusive(&s_chat_lock);
}

/* one signed request: /api/chat/<what>?id=<me>&nonce=..&proof=..<extra> */
static int chat_get(const char* what, const char* extra, char* out, int cap, int* st)
{
    const char* id = np_psnr_online_id();
    char ch[200], path[1000];   /* a line of 240 bytes is up to 720 percent-encoded */
    challenge_args(id, ch, sizeof ch);
    snprintf(path, sizeof path, "/api/chat/%s?id=%s%s%s", what, id, ch, extra);
    int n = mpnet_http_get(path, (unsigned char*)out, cap - 1, st);
    if (n < 0) { out[0] = 0; return -1; }
    out[n] = 0;
    return n;
}

static void chat_send_one(const char* text)
{
    static const char hx[] = "0123456789ABCDEF";
    char extra[16 + 3 * MPNET_CHAT_BYTES + 1], body[256]; int st = 0;
    size_t o = (size_t)snprintf(extra, sizeof extra, "&text=");
    for (const unsigned char* p = (const unsigned char*)text; *p && o + 4 < sizeof extra; p++) {
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || strchr("-_.~", *p))
            extra[o++] = (char)*p;
        else { extra[o++] = '%'; extra[o++] = hx[*p >> 4]; extra[o++] = hx[*p & 15]; }
    }
    extra[o] = 0;
    const int n = chat_get("send", extra, body, (int)sizeof body, &st);
    { size_t bl = n > 0 ? strlen(body) : 0; while (bl && (body[bl - 1] == '\n' || body[bl - 1] == '\r')) body[--bl] = 0; }
    if (st == 200 && !strncmp(body, "ok", 2)) { mpnet_log("chat: message sent (%u chars)", (unsigned)strlen(text)); return; }
    char why[96];
    if (st == 200 && !strncmp(body, "err ", 4)) snprintf(why, sizeof why, "%s", body + 4);
    else if (st == 429) snprintf(why, sizeof why, "Slow down");
    else snprintf(why, sizeof why, "%s", n < 0 ? "The server did not answer" : "The server refused it");
    mpnet_log("chat: message not sent -> %d %s", st, why);
    chat_system(why);
}

static DWORD WINAPI chat_thread(LPVOID unused)
{
    (void)unused;
    s_chat_tid = GetCurrentThreadId();
    static char body[8192];
    unsigned long long after = 0;
    int fails = 0, first = 1, scope = 0;
    char skey[48] = "";   /* the server's "scope ..." line last time */
    for (;;) {
        WaitForSingleObject(s_chat_ev, !chat_enabled() ? 5000 : fails > 2 ? 15000 : scope ? 1500 : 5000);
        if (!chat_enabled()) continue;
        for (;;) {   /* the queued messages, oldest first */
            char text[MPNET_CHAT_BYTES + 1];
            AcquireSRWLockExclusive(&s_chat_lock);
            const int have = s_chat_qn > 0;
            if (have) { memcpy(text, s_chat_q[0], sizeof text); memmove(s_chat_q[0], s_chat_q[1], sizeof s_chat_q[0] * (CHAT_QUEUE - 1)); s_chat_qn--; }
            ReleaseSRWLockExclusive(&s_chat_lock);
            if (!have) break;
            chat_send_one(text);
        }
        char extra[32]; int st = 0;
        snprintf(extra, sizeof extra, "&after=%llu", after);
        const int n = chat_get("poll", extra, body, (int)sizeof body, &st);
        if (st == 404) {   /* "not found" = an older server; "chat off" = a server without chat */
            mpnet_log("chat: this server has no text chat");
            InterlockedExchange(&s_chat_srv, 0);
            s_chat_tid = 0;
            return 0;
        }
        if (n < 0 || st != 200) { fails++; continue; }
        fails = 0;
        int new_scope = 0; unsigned long long last = 0; unsigned got = 0;
        const uint64_t now = mp_now_ms();
        AcquireSRWLockExclusive(&s_chat_lock);
        for (char* line = body; line && *line; ) {
            char* nl = strchr(line, '\n');
            if (!nl && n >= (int)sizeof body - 1) break;   /* review: a reply cut at the buffer's end: its last line is partial */
            if (nl) *nl = 0;
            size_t len = strlen(line);
            while (len && line[len - 1] == '\r') line[--len] = 0;
            unsigned long long id = 0; int off = 0;
            if (!strncmp(line, "scope ", 6)) {
                new_scope = !strncmp(line + 6, "party", 5) ? 1 : !strncmp(line + 6, "match", 5) ? 2 : 0;
                if (strncmp(line, skey, sizeof skey - 1)) {   /* a new party / match: what was said before is history */
                    first = 1;
                    if (skey[0]) { s_chat_n = 0; s_chat_seq++; }   /* review: the last party's lines are not this match's */
                    snprintf(skey, sizeof skey, "%s", line);
                }
            }
            else if (sscanf(line, "last %llu", &last) == 1) {}
            else if (sscanf(line, "msg %llu %n", &id, &off) == 1 && off > 0) {
                char* colon = strstr(line + off, ": ");
                if (colon && id > after) {
                    *colon = 0;
                    /* the first poll brings the scope's history: kept (shown while typing) but not faded in */
                    chat_add(id, line + off, colon + 2, first ? 0 : now);
                    after = id; got++;
                }
            }
            line = nl ? nl + 1 : NULL;
        }
        if (last && last < after) after = last;   /* the server restarted with lower ids */
        if (new_scope != s_chat_scope) { s_chat_scope = new_scope; s_chat_seq++; }
        ReleaseSRWLockExclusive(&s_chat_lock);
        if (new_scope != scope)
            mpnet_log("chat: %s", new_scope == 1 ? "party chat" : new_scope == 2 ? "match chat" : "not in a party or match");
        scope = new_scope;
        first = 0;
        if (got) mpnet_log("chat: %u new message(s)", got);
    }
}

int mpnet_chat_get(mpnet_chat_line* out, int max, unsigned* seq)
{
    int n = 0;
    if (seq) *seq = 0;
    if (!mpnet_chat_on() || max <= 0) return 0;
    AcquireSRWLockShared(&s_chat_lock);
    const int from = s_chat_n > max ? s_chat_n - max : 0;
    for (int i = from; i < s_chat_n; i++) out[n++] = s_chat[i];
    if (seq) *seq = s_chat_seq;
    ReleaseSRWLockShared(&s_chat_lock);
    return n;
}

int mpnet_chat_scope(void)
{
    if (!mpnet_chat_on()) return 0;
    AcquireSRWLockShared(&s_chat_lock);
    const int s = s_chat_scope;
    ReleaseSRWLockShared(&s_chat_lock);
    return s;
}

int mpnet_chat_send(const char* text)
{
    if (!mpnet_chat_on() || !text) return 0;
    char t[MPNET_CHAT_BYTES + 1]; size_t o = 0;
    for (const char* p = text; *p && o < MPNET_CHAT_BYTES; p++) t[o++] = ((unsigned char)*p < 32) ? ' ' : *p;
    if (((unsigned char)text[o] & 0xC0) == 0x80) {   /* cut inside a UTF-8 letter: that letter goes */
        while (o && ((unsigned char)t[o - 1] & 0xC0) == 0x80) o--;
        if (o && (unsigned char)t[o - 1] >= 0xC0) o--;
    }
    while (o && t[o - 1] == ' ') o--;
    t[o] = 0;
    { size_t i = 0; while (t[i] == ' ') i++; if (!t[i]) return 0; }
    AcquireSRWLockExclusive(&s_chat_lock);
    const int scope = s_chat_scope, ok = s_chat_qn < CHAT_QUEUE && scope;
    if (ok) memcpy(s_chat_q[s_chat_qn++], t, sizeof t);
    ReleaseSRWLockExclusive(&s_chat_lock);
    if (!scope) { chat_system("Not in a party or match"); return 0; }
    if (!ok) { chat_system("Slow down"); return 0; }
    if (s_chat_ev) SetEvent(s_chat_ev);
    return 1;
}

void mpnet_chat_enable(int on)
{
    if (s_chat_enabled < 0) chat_enabled();
    InterlockedExchange(&s_chat_enabled, on ? 1 : 0);
    mpnet_log("chat: %s", on ? "on" : "off");
    if (s_chat_ev) SetEvent(s_chat_ev);
}

static void chat_start(void)
{
    if (!chat_enabled()) mpnet_log("chat: off (PS3_CHAT=0); the in-game menu can turn it on");
    s_chat_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    InterlockedExchange(&s_chat_srv, 1);
    HANDLE h = s_chat_ev ? CreateThread(NULL, 0, chat_thread, NULL, 0, NULL) : NULL;
    if (h) { SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(h); }
    else { InterlockedExchange(&s_chat_srv, 0); mpnet_log("chat: no thread (text chat off)"); }
}
#else
int  mpnet_chat_get(mpnet_chat_line* out, int max, unsigned* seq) { (void)out; (void)max; if (seq) *seq = 0; return 0; }
int  mpnet_chat_scope(void) { return 0; }
int  mpnet_chat_send(const char* text) { (void)text; return 0; }
void mpnet_chat_enable(int on) { s_chat_enabled = on ? 1 : 0; }
static void chat_start(void) {}
#endif

/* ---- init (no guest memory pokes: the game's licence checks stay as shipped, see host\mpnet\LICENCE.md) ---- */
void mpnet_init(void)
{
    static int done;
    if (done || !mpnet_on()) return;
    done = 1;
    mpnet_log("on: server %s, http %d, online id \"%s\", p2p port %u", mpnet_server_host(), http_port(),
              np_psnr_online_id(), (unsigned)np_psnr_p2p_port());
    /* tell the server where this player's P2P socket is, for sceNpSignaling peer lookups (2026-11-13) */
    {   /* self-check of the sign-in maths against the server's Python (test_sam.py KNOWN_K / KNOWN_PROOF) */
        uint8_t k[32], pr[32]; char khex[65], phex[65];
        const char* t = "00112233445566778899aabbccddeeff"; const char* m = "gowa-acct:mptesta";
        const char* m2 = "0123456789abcdef0123456789abcdef:mptesta";
        mpnet_hmac_sha256(t, strlen(t), m, strlen(m), k); mpnet_hex(k, 32, khex);
        mpnet_hmac_sha256(k, 32, m2, strlen(m2), pr); mpnet_hex(pr, 32, phex);
        int ok = !strcmp(khex, "8505da6637238b6e5966d0fc1429e1e2857cd12cc730126419491e65c0701a8c") &&
                 !strcmp(phex, "428717eb20fef482f3412b5584e06437830bc3553048ee4d7347d59be0e1a17f");
        mpnet_log("sign-in self-check: %s", ok ? "ok" : "MISMATCH (HMAC-SHA256 differs from the server)");
    }
    /* sign in first (registers a new name), then tell the server where this player's P2P socket is, for
     * sceNpSignaling peer lookups; /hello proves the name with its own fresh challenge */
    mpnet_ticket(NULL, NULL);
    char path[460], ch[200], party[40] = ""; unsigned char body[256]; int st = 0;
    challenge_args(np_psnr_online_id(), ch, sizeof ch);
    /* private match (2026-11-13): PS3_MPNET_PARTY=<code> (launcher / Discord invite) -> the server matches this
     * player only with players who sent the same code. Only A-Z and 0-9 are passed on. */
    { const char* e = getenv("PS3_MPNET_PARTY"); size_t n = 0;
      if (e) for (; *e && n < 12; e++) { char c = *e; if (c >= 'a' && c <= 'z') c -= 32;
                                         if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) { if (!n) { strcpy(party, "&party="); n = 0; } party[7 + n++] = c; party[7 + n] = 0; } }
      if (n) { mpnet_log("private party code %s", party + 7); snprintf(s_party_code, sizeof s_party_code, "%s", party + 7); } }
    char lan[40] = "";
    if (s_local_ip) {
        const uint8_t* b = (const uint8_t*)&s_local_ip;
        snprintf(lan, sizeof lan, "&lan=%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    }
    /* caps=ready (2026-12-02): this exe has Ready / Start for private matches (Windows: the thread below) */
#ifdef _WIN32
    const char* caps = "&caps=ready";
#else
    const char* caps = "";
#endif
    snprintf(path, sizeof path, "/hello?id=%s&port=%u%s%s%s%s", np_psnr_online_id(), (unsigned)np_psnr_p2p_port(), ch, party, lan, caps);
    int n = mpnet_http_get(path, body, (int)sizeof body - 1, &st);
    /* internet play (2026-11-13): "ok <token> <udp port>" -> the game socket sends the token to that UDP port
     * (mpnet_udp_probe), so the server sees this PC's outside address + port behind a home router. */
    if (n > 0 && st == 200) {
        body[n] = 0;
        char tok[40] = ""; unsigned up = 0;
        if (sscanf((const char*)body, "ok %39s %u", tok, &up) == 2 && up > 0 && up < 65536) {
            snprintf(s_udp_token, sizeof s_udp_token, "%s", tok);
            s_udp_port = up;
            mpnet_log("address probe: udp port %u", up);
        }
        /* "ok <token> <udp port> start=1" (gowa_server.py; " ready=1" taken too): the server waits for the party leader's Start (older exes ignore it) */
        if (caps[0] && (strstr((const char*)body, " start=1") || strstr((const char*)body, " ready=1"))) s_srv_ready = 1;
    }
    if (s_party_code[0]) {
#ifdef _WIN32
        const char* how = "this server starts the party's match by itself (no Ready / Start)";
        if (s_srv_ready) {
            s_pt_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
            HANDLE h = s_pt_ev ? CreateThread(NULL, 0, party_thread, NULL, 0, NULL) : NULL;
            if (h) { SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(h);
                     how = "Ready / Start on (everyone presses Ready, then the leader presses Start)"; }
            else { s_srv_ready = 0; how = "no thread for Ready / Start (the leader's Start cannot be sent)"; }
        }
        mpnet_log("private match: %s", how);
#endif
    }
    chat_start();   /* text chat (2026-12-02): party + match; stops by itself on a server without chat */
}

/* The server's answer to /peer?id=<online id>: "<a.b.c.d> <port>". 0 on success, ip in host order. */
/* Internet play (2026-11-13): from the game's own P2P socket, send "MPN1UDP <token>" to the server's UDP probe port
 * (at most every 15 s; the sysNet P2P bind and sendto call this). The server records where it came from: the
 * router's outside address + port for this socket, which it then gives to the other players (/peer). It never
 * answers, so the game never sees anything from it. */
void mpnet_udp_probe(uintptr_t host_fd)
{
    static time_t last;
    time_t now = time(NULL);
    if (!mpnet_on() || !s_udp_token[0] || !s_udp_port || (last && now - last < 15)) return;
    uint32_t ip = server_ip();
    if (!ip) return;
    last = now;
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)s_udp_port); a.sin_addr.s_addr = ip;
    char msg[64];
    int n = snprintf(msg, sizeof msg, "MPN1UDP %s", s_udp_token);
    sendto((mp_sock)host_fd, msg, n, 0, (struct sockaddr*)&a, sizeof a);
}

/* ---- relay (2026-11-13): for players whose routers block a direct path. A peer the game keeps sending to without
 * hearing back for 3 s (the game itself gives up after 10 s) is switched to the server's relay: its packets go to the
 * server's UDP port as "MPR1" + token + peer name + payload; the server forwards them (same match only) as "MPR2" +
 * sender name + payload, which arrive here looking like they came from that peer's own address. PS3_MPNET_RELAY=1
 * relays every peer from the start (tests). */
typedef struct { char name[17]; uint32_t ip_be; uint16_t port; int relay; uint64_t first_send, last_recv, noted; } mp_rpeer;
static mp_rpeer s_rpeers[16];
static int s_nrpeers;

static uint64_t mp_now_ms(void)
{
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timeval tv; gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000u + (uint64_t)tv.tv_usec / 1000u;
#endif
}

static int relay_forced(void)
{
    const char* e = getenv("PS3_MPNET_RELAY");
    return e && e[0] == '1';
}

static void rpeer_note(const char* name, uint32_t ip_be, uint16_t port)
{
    mp_rpeer* p = NULL;
    for (int i = 0; i < s_nrpeers; i++) if (!strcmp(s_rpeers[i].name, name)) p = &s_rpeers[i];
    if (!p) {
        if (s_nrpeers >= (int)(sizeof s_rpeers / sizeof s_rpeers[0])) {
            /* 2026-12-02: full (16 players over a long session): reuse the one named longest ago, not one of this
             * match (they were all named just now), instead of leaving the new player without the relay */
            p = &s_rpeers[0];
            for (int i = 1; i < s_nrpeers; i++) if (s_rpeers[i].noted < p->noted) p = &s_rpeers[i];
            mpnet_log("relay: peer table full, %s replaces %s", name, p->name);
        } else p = &s_rpeers[s_nrpeers++];
        memset(p, 0, sizeof *p);
        snprintf(p->name, sizeof p->name, "%s", name);
    }
    p->ip_be = ip_be; p->port = port; p->first_send = 0; p->last_recv = 0; p->noted = mp_now_ms();
    p->relay = relay_forced();
    if (p->relay) mpnet_log("relay: %s through the server from the start (PS3_MPNET_RELAY)", name);
}

int mpnet_p2p_wrap(const void* dst, const void* buf, int len, void* out, int cap, void* via)
{
    const struct sockaddr_in* d = (const struct sockaddr_in*)dst;
    if (!mpnet_on() || !s_udp_token[0] || !s_udp_port || len <= 0 || len > 1400 || cap < len + 52) return 0;
    mp_rpeer* p = NULL;
    for (int i = 0; i < s_nrpeers; i++)
        if (s_rpeers[i].ip_be == d->sin_addr.s_addr && s_rpeers[i].port == ntohs(d->sin_port)) p = &s_rpeers[i];
    if (!p) return 0;
    uint64_t now = mp_now_ms();
    if (!p->first_send) p->first_send = now;
    if (!p->relay && now - p->first_send > 3000 && (!p->last_recv || now - p->last_recv > 3000)) {
        p->relay = 1;
        mpnet_log("relay: nothing from %s for 3 s, its packets now go through the server", p->name);
    }
    if (!p->relay) return 0;
    char* o = (char*)out;
    memcpy(o, "MPR1", 4);
    memcpy(o + 4, s_udp_token, 32);
    memset(o + 36, 0, 16);
    memcpy(o + 36, p->name, strlen(p->name));
    memcpy(o + 52, buf, (size_t)len);
    struct sockaddr_in* v = (struct sockaddr_in*)via;
    memset(v, 0, sizeof *v);
    v->sin_family = AF_INET; v->sin_port = htons((uint16_t)s_udp_port); v->sin_addr.s_addr = server_ip();
    return len + 52;
}

int mpnet_p2p_unwrap(const void* from, void* buf, int len, void* peer_from)
{
    const struct sockaddr_in* f = (const struct sockaddr_in*)from;
    if (!mpnet_on() || !s_nrpeers) return -1;
    uint64_t now = mp_now_ms();
    if (s_udp_port && f->sin_addr.s_addr == server_ip() && ntohs(f->sin_port) == s_udp_port) {
        char* b = (char*)buf;
        if (len < 20 || memcmp(b, "MPR2", 4)) return -2;          /* the server sends nothing else: drop */
        char name[17]; memcpy(name, b + 4, 16); name[16] = 0;
        for (int i = 0; i < s_nrpeers; i++) {
            if (strcmp(s_rpeers[i].name, name)) continue;
            /* MEASURED n22: a relayed packet must not count as "the direct path works" (last_recv is direct only),
             * and a peer that relays to us cannot hear us directly either: relay back at once, so both sides switch
             * together well before the game's 10 s timeout. */
            if (!s_rpeers[i].relay) {
                s_rpeers[i].relay = 1;
                mpnet_log("relay: %s reaches us through the server, so we answer the same way", name);
            }
            struct sockaddr_in* pf = (struct sockaddr_in*)peer_from;
            memset(pf, 0, sizeof *pf);
            pf->sin_family = AF_INET; pf->sin_addr.s_addr = s_rpeers[i].ip_be; pf->sin_port = htons(s_rpeers[i].port);
            memmove(b, b + 20, (size_t)(len - 20));
            return len - 20;
        }
        return -2;                                                  /* a sender we were not matched with */
    }
    for (int i = 0; i < s_nrpeers; i++)
        if (s_rpeers[i].ip_be == f->sin_addr.s_addr && s_rpeers[i].port == ntohs(f->sin_port)) {
            /* test only: PS3_MPNET_TEST_BLOCK_DIRECT=1 drops direct packets from peers, like a router that blocks
             * them, so the automatic switch to the relay can be tested on one PC */
            const char* tb = getenv("PS3_MPNET_TEST_BLOCK_DIRECT");
            if (tb && tb[0] == '1') return -2;
            s_rpeers[i].last_recv = now;
        }
    return -1;
}

int mpnet_peer_lookup(const char* online_id, uint32_t* ip, uint16_t* port)
{
    char path[160]; char body[256]; int st = 0;
    snprintf(path, sizeof path, "/peer?id=%s", online_id);
    int n = mpnet_http_get(path, (unsigned char*)body, (int)sizeof body - 1, &st);
    if (n <= 0 || st != 200) return -1;
    body[n] = 0;
    unsigned a, b, c, d, p;
    if (sscanf(body, "%u.%u.%u.%u %u", &a, &b, &c, &d, &p) != 5 || a > 255 || b > 255 || c > 255 || d > 255 || p > 65535)
        return -1;
    uint32_t v = (a << 24) | (b << 16) | (c << 8) | d;
    uint32_t be = htonl(v);
    int known = -1;
    for (int i = 0; i < s_npeers; i++) if (s_peers[i] == be) known = i;
    if (known >= 0) s_peer_seen[known] = mp_now_ms();   /* named again: kept longest */
    else if (!mpnet_ip_allowed(be)) {
        /* A peer on another PC, named by our signed-in server. Internet play (2026-11-13): an outside address is fine
         * too (the server saw that player's own game socket there); never loopback-like, multicast or broadcast
         * addresses from the server, and PS3_MPNET_LAN_ONLY=1 keeps the old home-network-only rule. */
        const uint8_t* q = (const uint8_t*)&be;
        int lan_only = getenv("PS3_MPNET_LAN_ONLY") && getenv("PS3_MPNET_LAN_ONLY")[0] == '1';
        if (q[0] == 0 || q[0] >= 224 || (lan_only && !ip_private(be))) {
            mpnet_log("peer %s at %s refused", online_id, body); return -1;
        }
        /* 2026-12-02: a full table (16 players over a long session) replaces the one named longest ago instead of
         * leaving the new player out; this match's players were all named just now */
        int slot = s_npeers;
        if (slot >= (int)(sizeof s_peers / sizeof s_peers[0])) {
            slot = 0;
            for (int i = 1; i < s_npeers; i++) if (s_peer_seen[i] < s_peer_seen[slot]) slot = i;
        }
        s_peers[slot] = be; s_peer_seen[slot] = mp_now_ms();
        if (slot == s_npeers) s_npeers++;
        mpnet_log("peer %s at %u.%u.%u.%u:%u allowed (named by the server)", online_id, a, b, c, d, p);
    }
    *ip = v; *port = (uint16_t)p;
    rpeer_note(online_id, be, (uint16_t)p);
    return 0;
}
