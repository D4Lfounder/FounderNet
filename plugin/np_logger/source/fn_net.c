// FounderNet server client: speaks the shadNet protocol over TCP.
// Packet: [type u8][command u16 LE][size u32 LE, incl. header][id u64 LE] then payload.
// Request payload: [u32 LE length][protobuf]. Reply payload: [error u8][u32 length][protobuf].
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <orbis/libkernel.h>
#include "fn_net.h"
#ifndef FN_NET_VERSION
#define FN_NET_VERSION "0.7.1"
#endif

// ---- sceNet (declared here: the toolchain's resolver prototypes are incomplete)
typedef struct { uint8_t len, family; uint16_t port; uint32_t addr; uint8_t zero[8]; } FnSockaddrIn;
int sceNetSocket(const char *, int, int, int);
int sceNetConnect(int, const void *, uint32_t);
int sceNetSend(int, const void *, size_t, int);
int sceNetRecv(int, void *, size_t, int);
int sceNetSendto(int, const void *, size_t, int, const void *, uint32_t);
int sceNetRecvfrom(int, void *, size_t, int, void *, uint32_t *);
int sceNetSetsockopt(int, int, int, const void *, uint32_t);
int sceNetSocketClose(int);
int sceNetInetPton(int, const char *, void *);
int sceNetResolverCreate(const char *, int, int);
int sceNetResolverStartNtoa(int, const char *, uint32_t *, int, int, int);
int sceNetResolverDestroy(int);
#define NET_SOL_SOCKET 0xffff
#define NET_SO_RCVTIMEO 0x1006

enum { CMD_LOGIN = 0, CMD_CREATE = 2, CMD_SET_CLIENT_VERSION = 13, CMD_CONTEXT_START = 100, CMD_CREATE_ROOM = 101, CMD_LEAVE_ROOM = 103 };
enum { PKT_REQUEST = 0, PKT_REPLY = 1, PKT_NOTIFY = 2, PKT_SERVERINFO = 3 };

// ---------------------------------------------------------------- protobuf
typedef struct { uint8_t *b; uint32_t n, cap; } Pb;
static void pb_put(Pb *p, const void *d, uint32_t n)
{
    if (p->n + n > p->cap) {
        uint32_t c = p->cap ? p->cap * 2 : 256;
        while (c < p->n + n) c *= 2;
        p->b = (uint8_t *)realloc(p->b, c); p->cap = c;
    }
    memcpy(p->b + p->n, d, n); p->n += n;
}
static void pb_varint(Pb *p, uint64_t v)
{
    uint8_t t[10]; int i = 0;
    do { t[i] = v & 0x7f; v >>= 7; if (v) t[i] |= 0x80; i++; } while (v);
    pb_put(p, t, i);
}
static void pb_uint(Pb *p, int field, uint64_t v) { if (!v) return; pb_varint(p, (uint64_t)field << 3); pb_varint(p, v); }
static void pb_bytes(Pb *p, int field, const void *d, uint32_t n) { pb_varint(p, (uint64_t)field << 3 | 2); pb_varint(p, n); if (n) pb_put(p, d, n); }
static void pb_str(Pb *p, int field, const char *s) { if (s && *s) pb_bytes(p, field, s, strlen(s)); }
static void pb_msg(Pb *p, int field, Pb *m) { pb_bytes(p, field, m->b, m->n); free(m->b); memset(m, 0, sizeof(*m)); }
static void pb_bin_attrs(Pb *p, int field, const FnBinAttr *a, uint32_t n)
{
    for (uint32_t i = 0; a && i < n; i++) {
        Pb m = {0};
        pb_uint(&m, 1, a[i].id);
        pb_bytes(&m, 2, a[i].data, (uint32_t)a[i].size);
        pb_msg(p, field, &m);
    }
}

// Reader: walk fields of one message.
typedef struct { const uint8_t *p, *end; } PbR;
static bool pbr_varint(PbR *r, uint64_t *v)
{
    *v = 0;
    for (int s = 0; r->p < r->end && s < 64; s += 7) {
        uint8_t c = *r->p++;
        *v |= (uint64_t)(c & 0x7f) << s;
        if (!(c & 0x80)) return true;
    }
    return false;
}
// Next field: returns false at the end. For length fields, *data/*len are set.
static bool pbr_next(PbR *r, int *field, uint64_t *val, const uint8_t **data, uint32_t *len)
{
    uint64_t key;
    if (r->p >= r->end || !pbr_varint(r, &key)) return false;
    *field = (int)(key >> 3);
    switch (key & 7) {
    case 0: return pbr_varint(r, val);
    case 1: if (r->end - r->p < 8) return false; memcpy(val, r->p, 8); r->p += 8; return true;
    case 5: if (r->end - r->p < 4) return false; *val = 0; memcpy(val, r->p, 4); r->p += 4; return true;
    case 2: {
        uint64_t n;
        if (!pbr_varint(r, &n) || (uint64_t)(r->end - r->p) < n) return false;
        *data = r->p; *len = (uint32_t)n; r->p += n; return true;
    }
    default: return false;
    }
}

// ---------------------------------------------------------------- connection
static char g_host[96], g_name[17], g_pass[64], g_title[16];
static uint16_t g_port = 31313;
static uint32_t g_ip;           // server address (network order)
static int g_sock = -1;
static volatile bool g_ready;
static uint64_t g_nextId = 1;
static OrbisPthreadMutex g_sendLock;

// One request at a time waits for its reply.
static OrbisPthreadMutex g_reqLock;
static volatile uint64_t g_waitId;
static volatile bool g_gotReply;
static uint8_t g_replyErr;
static uint8_t *g_replyBuf; static uint32_t g_replyLen;

static bool resolve(void)
{
    if (sceNetInetPton(2, g_host, &g_ip) == 1) return true;
    int rid = sceNetResolverCreate("fn_resolver", 0, 0);
    if (rid < 0) { log_line("server: resolver create failed 0x%x", rid); return false; }
    int r = sceNetResolverStartNtoa(rid, g_host, &g_ip, 5 * 1000 * 1000, 3, 0);
    sceNetResolverDestroy(rid);
    if (r < 0) { log_line("server: can't look up %s (0x%x)", g_host, r); return false; }
    return true;
}

static void ip_text(uint32_t nbo, char *out)
{
    const uint8_t *b = (const uint8_t *)&nbo;
    sprintf(out, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

static bool send_all(const uint8_t *d, uint32_t n)
{
    while (n) {
        int r = sceNetSend(g_sock, d, n, 0);
        if (r <= 0) return false;
        d += r; n -= r;
    }
    return true;
}
static bool recv_all(uint8_t *d, uint32_t n)
{
    while (n) {
        int r = sceNetRecv(g_sock, d, n, 0);
        if (r <= 0) return false;
        d += r; n -= r;
    }
    return true;
}

static uint64_t next_id(void)
{
    scePthreadMutexLock(&g_sendLock);
    uint64_t id = g_nextId++;
    scePthreadMutexUnlock(&g_sendLock);
    return id;
}
static uint64_t send_packet(uint16_t cmd, const Pb *body, uint64_t id)
{
    uint32_t bodyLen = body ? body->n : 0;
    uint32_t size = 15 + 4 + bodyLen;
    uint8_t *pkt = (uint8_t *)malloc(size);
    scePthreadMutexLock(&g_sendLock);
    pkt[0] = PKT_REQUEST;
    memcpy(pkt + 1, &cmd, 2); memcpy(pkt + 3, &size, 4); memcpy(pkt + 7, &id, 8);
    memcpy(pkt + 15, &bodyLen, 4);
    if (bodyLen) memcpy(pkt + 19, body->b, bodyLen);
    bool ok = send_all(pkt, size);
    scePthreadMutexUnlock(&g_sendLock);
    free(pkt);
    return ok ? id : 0;
}

// Sends a request and waits for its reply (reader thread fills it in).
// Returns the server's error byte (0 = ok) or -1 on timeout. *out/*outLen = reply protobuf.
static int request(uint16_t cmd, Pb *body, const uint8_t **out, uint32_t *outLen, int timeoutMs)
{
    scePthreadMutexLock(&g_reqLock);
    g_gotReply = false;
    free(g_replyBuf); g_replyBuf = NULL; g_replyLen = 0;
    uint64_t id = next_id();
    g_waitId = id; // set before sending so a fast reply is not missed
    id = send_packet(cmd, body, id);
    if (body) { free(body->b); memset(body, 0, sizeof(*body)); }
    int res = -1;
    if (id) {
        for (int t = 0; t < timeoutMs && !g_gotReply; t += 10) sceKernelUsleep(10000);
        if (g_gotReply) res = g_replyErr;
    }
    if (out) { *out = g_replyBuf; *outLen = g_replyLen; }
    scePthreadMutexUnlock(&g_reqLock);
    return res;
}

static void handle_notification(uint16_t type, const uint8_t *d, uint32_t n)
{
    if (type == 19 && n >= 4) { // server is signing us out: show why
        PbR r = { d + 4, d + n }; int f; uint64_t v = 0; const uint8_t *s = NULL; uint32_t l = 0;
        while (pbr_next(&r, &f, &v, &s, &l))
            if (f == 2) log_line("server: signed out: %.*s", (int)l, (const char *)s);
        return;
    }
    if (type != 10) { log_line("server: notification %u (%u bytes)", type, n); return; }
    if (n < 4) return;
    PbR r = { d + 4, d + n };
    int f; uint64_t v = 0; const uint8_t *s; uint32_t l;
    uint64_t room = 0; uint32_t ev = 0, cause = 0; char who[17] = "";
    while (pbr_next(&r, &f, &v, &s, &l)) {
        if (f == 2) room = v; else if (f == 3) ev = (uint32_t)v; else if (f == 4) cause = (uint32_t)v;
        else if (f == 6) { // member
            PbR m = { s, s + l }; int mf; uint64_t mv; const uint8_t *ms; uint32_t ml;
            while (pbr_next(&m, &mf, &mv, &ms, &ml))
                if (mf == 1 && ml < sizeof(who)) { memcpy(who, ms, ml); who[ml] = 0; }
        }
    }
    log_line("server: room 0x%llx event 0x%x cause %u player %s", (unsigned long long)room, ev, cause, who);
}

static void *connect_thread(void *arg);
static void *reader_thread(void *arg)
{
    uint8_t hdr[15];
    while (recv_all(hdr, 15)) {
        uint16_t cmd; uint32_t size; uint64_t id;
        memcpy(&cmd, hdr + 1, 2); memcpy(&size, hdr + 3, 4); memcpy(&id, hdr + 7, 8);
        if (size < 15 || size > 0x800000) break;
        uint32_t n = size - 15;
        uint8_t *d = n ? (uint8_t *)malloc(n) : NULL;
        if (n && !recv_all(d, n)) { free(d); break; }
        if (hdr[0] == PKT_REPLY && id == g_waitId) {
            g_replyErr = n ? d[0] : 0;
            g_replyLen = 0;
            if (n >= 5) {
                uint32_t pl; memcpy(&pl, d + 1, 4);
                if (pl <= n - 5) { g_replyBuf = (uint8_t *)malloc(pl ? pl : 1); memcpy(g_replyBuf, d + 5, pl); g_replyLen = pl; }
            }
            g_gotReply = true;
        } else if (hdr[0] == PKT_NOTIFY) {
            handle_notification(cmd, d, n);
        }
        free(d);
    }
    log_line("server: connection lost, reconnecting in 10 s");
    g_ready = false;
    sceNetSocketClose(g_sock);
    g_sock = -1;
    sceKernelUsleep(10 * 1000 * 1000);
    OrbisPthread th;
    scePthreadCreate(&th, NULL, connect_thread, NULL, "fn_srv_conn");
    return NULL;
}

// Tells the server our outside address (its STUN listener records it for other players).
static void stun_ping(void)
{
    int s = sceNetSocket("fn_stun", 2, 2, 0);
    if (s < 0) return;
    int tmo = 2 * 1000 * 1000;
    sceNetSetsockopt(s, NET_SOL_SOCKET, NET_SO_RCVTIMEO, &tmo, 4);
    uint8_t pkt[6 + 1 + 16 + 4] = { 0xFF, 0x83, 0xFF, 0xFF, 0xFF, 0xFF, 0x01 };
    strncpy((char *)pkt + 7, g_name, 16);
    FnSockaddrIn to = { sizeof(FnSockaddrIn), 2, (uint16_t)((g_port + 1) >> 8 | (g_port + 1) << 8), g_ip, {0} };
    sceNetSendto(s, pkt, sizeof(pkt), 0, &to, sizeof(to));
    uint8_t rep[64]; FnSockaddrIn from; uint32_t fl = sizeof(from);
    int n = sceNetRecvfrom(s, rep, sizeof(rep), 0, &from, &fl);
    if (n >= 12) {
        uint32_t ip; uint16_t port; char t[20];
        memcpy(&ip, rep + 6, 4); memcpy(&port, rep + 10, 2);
        ip_text(ip, t);
        log_line("server: your outside address is %s:%u", t, (unsigned)((port >> 8) | (port << 8 & 0xff00)));
    } else {
        log_line("server: no reply on UDP %u (0x%x)", g_port + 1, n);
    }
    sceNetSocketClose(s);
}

static int do_login(void)
{
    Pb b = {0};
    pb_str(&b, 1, g_name); pb_str(&b, 2, g_pass); pb_str(&b, 4, g_title);
    const uint8_t *o; uint32_t ol;
    return request(CMD_LOGIN, &b, &o, &ol, 5000);
}

static void *connect_thread(void *arg)
{
    for (int attempt = 0; attempt < 5 && !g_ready; attempt++) {
        if (attempt) sceKernelUsleep(10 * 1000 * 1000);
        if (!resolve()) continue;
        char t[20]; ip_text(g_ip, t);
        g_sock = sceNetSocket("fn_server", 2, 1, 0);
        if (g_sock < 0) { log_line("server: socket failed 0x%x", g_sock); continue; }
        FnSockaddrIn to = { sizeof(FnSockaddrIn), 2, (uint16_t)(g_port >> 8 | g_port << 8), g_ip, {0} };
        int r = sceNetConnect(g_sock, &to, sizeof(to));
        if (r < 0) { log_line("server: can't connect to %s (%s:%u) 0x%x", g_host, t, g_port, r); sceNetSocketClose(g_sock); g_sock = -1; continue; }
        uint8_t si[19];
        if (!recv_all(si, sizeof(si)) || si[0] != PKT_SERVERINFO) { log_line("server: bad hello"); sceNetSocketClose(g_sock); g_sock = -1; continue; }
        uint32_t proto; memcpy(&proto, si + 15, 4);
        log_line("server: connected to %s (%s:%u), protocol %u", g_host, t, g_port, proto);
        OrbisPthread th;
        scePthreadCreate(&th, NULL, reader_thread, NULL, "fn_srv_rd");

        int e = do_login();
        if (e != 0) {
            log_line("server: login as %s failed (%d), creating the account", g_name, e);
            Pb b = {0};
            char mail[64]; snprintf(mail, sizeof(mail), "%s@foundernet.local", g_name);
            pb_str(&b, 1, g_name); pb_str(&b, 2, g_pass); pb_str(&b, 4, mail);
            int ce = request(CMD_CREATE, &b, NULL, NULL, 5000);
            if (ce != 0) log_line("server: create account failed (%d)", ce);
            e = do_login();
        }
        if (e != 0) { log_line("server: login failed (%d)", e); return NULL; }
        // The server checks the client version (clientversions.cfg) and signs out clients that send none.
        Pb vb = {0}; pb_str(&vb, 1, "FounderNet-" FN_NET_VERSION);
        int ve = request(CMD_SET_CLIENT_VERSION, &vb, NULL, NULL, 3000);
        if (ve != 0) log_line("server: client version not accepted (%d)", ve);
        Pb b = {0}; pb_uint(&b, 1, 1);
        request(CMD_CONTEXT_START, &b, NULL, NULL, 3000);
        log_line("server: signed in as %s", g_name);
        g_ready = true;
        stun_ping();
    }
    return NULL;
}

void fn_net_start(const char *server, const char *name, const char *password, const char *titleId)
{
    scePthreadMutexInit(&g_sendLock, NULL, "fn_srv_send");
    scePthreadMutexInit(&g_reqLock, NULL, "fn_srv_req");
    strncpy(g_host, server, sizeof(g_host) - 1);
    char *colon = strchr(g_host, ':');
    if (colon) { *colon = 0; g_port = (uint16_t)atoi(colon + 1); }
    strncpy(g_name, name, sizeof(g_name) - 1);
    strncpy(g_pass, password, sizeof(g_pass) - 1);
    strncpy(g_title, titleId, sizeof(g_title) - 1);
    OrbisPthread th;
    scePthreadCreate(&th, NULL, connect_thread, NULL, "fn_srv_conn");
}

bool fn_net_ready(void) { return g_ready; }

bool fn_net_create_room(const FnCreateRoom *in, uint64_t *roomId, uint32_t *memberId)
{
    if (!g_ready) return false;
    static uint32_t reqId;
    Pb b = {0};
    pb_uint(&b, 1, ++reqId);
    pb_uint(&b, 2, in->maxSlots); pb_uint(&b, 3, in->teamId); pb_uint(&b, 4, in->worldId);
    pb_uint(&b, 5, in->lobbyId); pb_uint(&b, 6, in->flags);
    pb_uint(&b, 10, in->internalAttrCount);
    pb_bin_attrs(&b, 13, in->externalAttrs, in->externalAttrCount);
    pb_bin_attrs(&b, 14, in->memberAttrs, in->memberAttrCount);
    if (in->hasSig) { pb_uint(&b, 17, in->sigType); pb_uint(&b, 18, in->sigFlag); pb_uint(&b, 19, in->sigMainMember); }
    pb_bin_attrs(&b, 20, in->internalAttrs, in->internalAttrCount);
    pb_uint(&b, 21, 1); // ids are account ids
    const uint8_t *o; uint32_t ol;
    int e = request(CMD_CREATE_ROOM, &b, &o, &ol, 3000);
    if (e != 0) { log_line("server: create room failed (%d)", e); return false; }
    PbR r = { o, o + ol }; int f; uint64_t v = 0; const uint8_t *s; uint32_t l;
    *roomId = 0; *memberId = 1;
    while (pbr_next(&r, &f, &v, &s, &l)) {
        if (f == 1) *roomId = v;
        else if (f == 5) *memberId = (uint32_t)v;
    }
    return *roomId != 0;
}

void fn_net_leave_room(uint64_t roomId)
{
    if (!g_ready || !roomId) return;
    Pb b = {0}; pb_uint(&b, 1, roomId);
    int e = request(CMD_LEAVE_ROOM, &b, NULL, NULL, 3000);
    log_line("server: left room 0x%llx (%d)", (unsigned long long)roomId, e);
}
