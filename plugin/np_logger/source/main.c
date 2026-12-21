// FounderNet PS4 plugin (GoldHEN).
//
// v0.2 "signed in": makes the console report that it is signed in to the
// network as your FounderNet name, with PS Plus, and logs every PSN (NP) call
// so we can see what the game does next. Matchmaking is still log-only.
//
// Config: /data/FounderNet/config.ini   (name=YourName, 3-16 letters/digits/-/_)
// Log:    /data/FounderNet/logs/<TITLE_ID>.log
//
// Part of FounderNet. License: GPL-3.0 (see plugin/README.md).

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>

#include "plugin_common.h"
#include <orbis/libkernel.h>
#include <orbis/UserService.h>
#include "fn_hook.h"
#include "fn_net.h"

attr_public const char *g_pluginName = "foundernet";
attr_public const char *g_pluginDesc = "FounderNet: PSN replacement for jailbroken PS4s";
attr_public const char *g_pluginAuth = "Here We Come Studio";
attr_public uint32_t g_pluginVersion = 0x00000701; // 7.01 (FounderNet v0.7.1)
#define FN_VERSION "0.7.1"

#define FN_DIR      "/data/FounderNet"
#define FN_LOGDIR   "/data/FounderNet/logs"
#define FN_CONFIG   "/data/FounderNet/config.ini"
#define LOG_FIRST_N 30
#define LOG_EVERY_N 500

// ---- NP values (from shadPS4's np_manager.h / np_error.h) ----
#define NP_STATE_SIGNED_IN      2
#define NP_REACHABILITY_REACHABLE 2
#define NP_ONLINEID_MAX         16

typedef struct { char data[NP_ONLINEID_MAX]; int8_t term; int8_t dummy[3]; } NpOnlineId;
typedef struct { NpOnlineId handle; uint8_t opt[8]; uint8_t reserved[8]; } NpId;
typedef struct { bool authorized; uint8_t reserved[32]; } NpCheckPlusResult;

typedef void (*NpStateCallbackA)(int32_t userId, uint32_t state, void *userdata);
typedef void (*NpReachCallback)(int32_t userId, uint32_t state, void *userdata);

static struct proc_info g_proc;
static int g_logFd = -1;
static OrbisPthreadMutex g_lock;
static char g_name[NP_ONLINEID_MAX + 1] = "FN_Player";
static uint64_t g_accountId;

// ---------------------------------------------------------------- logging
void log_line(const char *fmt, ...)
{
    if (g_logFd < 0) return;
    char buf[512];
    uint64_t t = sceKernelGetProcessTime();
    int n = snprintf(buf, sizeof(buf), "[%llu.%03llu] ",
                     (unsigned long long)(t / 1000000), (unsigned long long)((t / 1000) % 1000));
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(buf) - 2) n = sizeof(buf) - 2;
    buf[n++] = '\n';
    scePthreadMutexLock(&g_lock);
    sceKernelWrite(g_logFd, buf, n);
    scePthreadMutexUnlock(&g_lock);
}

// ---------------------------------------------------------------- hook plumbing
typedef uint64_t (*np_fn8_t)(uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t, uint64_t);

typedef struct {
    const char *lib;
    const char *name;
    FnHook *detour;
    void *hook;
    int installed;
} HookEntry;

#define LOG_CALL(fn, n, r)                                                                \
    if ((n) <= LOG_FIRST_N || (n) % LOG_EVERY_N == 0)                                     \
        log_line(#fn " #%u (0x%llx, 0x%llx, 0x%llx, 0x%llx, 0x%llx, 0x%llx) -> 0x%x",     \
                 (n), (unsigned long long)a, (unsigned long long)b, (unsigned long long)c, \
                 (unsigned long long)d, (unsigned long long)e, (unsigned long long)f,     \
                 (uint32_t)(r))

// Pass-through hook: log and call the real function.
#define NP_HOOK(fn)                                                                      \
    static FnHook Detour_##fn;                                                           \
    static uint32_t Calls_##fn;                                                          \
    static uint64_t fn##_hook(uint64_t a, uint64_t b, uint64_t c, uint64_t d,            \
                              uint64_t e, uint64_t f, uint64_t g, uint64_t h)            \
    {                                                                                    \
        uint32_t n = __atomic_add_fetch(&Calls_##fn, 1, __ATOMIC_RELAXED);               \
        uint64_t r = ((np_fn8_t)Detour_##fn.stub)(a, b, c, d, e, f, g, h);        \
        LOG_CALL(fn, n, r);                                                              \
        return r;                                                                        \
    }

// Hand-written hook: body defined below as fn##_impl.
#define NP_HOOK_CUSTOM(fn)                                                               \
    static FnHook Detour_##fn;                                                           \
    static uint32_t Calls_##fn;                                                          \
    static uint64_t fn##_impl(uint64_t a, uint64_t b, uint64_t c, uint64_t d,            \
                              uint64_t e, uint64_t f, uint64_t g, uint64_t h);           \
    static uint64_t fn##_hook(uint64_t a, uint64_t b, uint64_t c, uint64_t d,            \
                              uint64_t e, uint64_t f, uint64_t g, uint64_t h)            \
    {                                                                                    \
        uint32_t n = __atomic_add_fetch(&Calls_##fn, 1, __ATOMIC_RELAXED);               \
        uint64_t r = fn##_impl(a, b, c, d, e, f, g, h);                                  \
        LOG_CALL(fn, n, r);                                                              \
        return r;                                                                        \
    }

#define REAL(fn, ...) ((np_fn8_t)Detour_##fn.stub)(__VA_ARGS__)
#define IMPL(fn) static uint64_t fn##_impl(uint64_t a, uint64_t b, uint64_t c, uint64_t d, \
                                           uint64_t e, uint64_t f, uint64_t g, uint64_t h)

#include "hooks_gen.h"

// ---------------------------------------------------------------- fake async requests
// Requests we answered ourselves (availability, plus checks). PollAsync/WaitAsync
// report them as finished with result 0 instead of asking Sony's servers.
#define MAX_FAKE_REQ 64
static int32_t g_fakeReq[MAX_FAKE_REQ];
static void fake_req_add(int32_t id)
{
    for (int i = 0; i < MAX_FAKE_REQ; i++)
        if (g_fakeReq[i] == 0 || g_fakeReq[i] == id) { g_fakeReq[i] = id; return; }
}
static bool fake_req_has(int32_t id)
{
    for (int i = 0; i < MAX_FAKE_REQ; i++) if (g_fakeReq[i] == id) return true;
    return false;
}

// ---------------------------------------------------------------- state callbacks
// Games register a callback to hear when the user signs in. We tell them
// "signed in" on the next sceNpCheckCallback, the way the real library would.
static NpStateCallbackA g_stateCb; static void *g_stateUd; static bool g_stateFired;
static NpReachCallback  g_reachCb; static void *g_reachUd; static bool g_reachFired;
static int32_t g_userId = -1;

static void learn_user(uint64_t uid)
{
    int32_t u = (int32_t)uid;
    if (g_userId == -1 && u != -1 && u != 0) { g_userId = u; log_line("learned game user id 0x%x", u); }
}
static int32_t user_id(void)
{
    if (g_userId == -1) {
        int32_t u = -1;
        if (sceUserServiceGetInitialUser(&u) == 0 && u != -1) g_userId = u;
    }
    return g_userId;
}

// ---------------------------------------------------------------- identity answers
IMPL(sceNpGetState)          // (userId, u32* state)
{
    learn_user(a);
    if (b) *(uint32_t *)b = NP_STATE_SIGNED_IN;
    return 0;
}
IMPL(sceNpGetOnlineId)       // (userId, NpOnlineId*)
{
    learn_user(a);
    if (!b) return 0x80550003;
    NpOnlineId *o = (NpOnlineId *)b;
    memset(o, 0, sizeof(*o));
    strncpy(o->data, g_name, NP_ONLINEID_MAX);
    return 0;
}
IMPL(sceNpGetNpId)           // (userId, NpId*)
{
    learn_user(a);
    if (!b) return 0x80550003;
    NpId *id = (NpId *)b;
    memset(id, 0, sizeof(*id));
    strncpy(id->handle.data, g_name, NP_ONLINEID_MAX);
    return 0;
}
IMPL(sceNpGetAccountIdA)     // (userId, u64* accountId)
{
    learn_user(a);
    if (b) *(uint64_t *)b = g_accountId;
    return 0;
}
IMPL(sceNpGetNpReachabilityState) // (userId, u32* state)
{
    learn_user(a);
    if (b) *(uint32_t *)b = NP_REACHABILITY_REACHABLE;
    return 0;
}
IMPL(sceNpHasSignedUp)       // (userId, bool*)
{
    learn_user(a);
    if (b) *(bool *)b = true;
    return 0;
}
IMPL(sceNpCheckNpAvailability)  { fake_req_add((int32_t)a); return 0; } // (reqId, onlineId*)
IMPL(sceNpCheckNpAvailabilityA) { learn_user(b); fake_req_add((int32_t)a); return 0; } // (reqId, userId)
IMPL(sceNpCheckNpReachability)  { learn_user(b); fake_req_add((int32_t)a); return 0; } // (reqId, userId)
IMPL(sceNpCheckPlus)         // (reqId, const param*, result*)
{
    if (c) ((NpCheckPlusResult *)c)->authorized = true;
    fake_req_add((int32_t)a);
    return 0;
}
IMPL(sceNpPollAsync)         // (reqId, s32* result) -> 0 = finished
{
    if (fake_req_has((int32_t)a)) { if (b) *(int32_t *)b = 0; return 0; }
    return REAL(sceNpPollAsync, a, b, c, d, e, f, g, h);
}
IMPL(sceNpWaitAsync)         // (reqId, s32* result)
{
    if (fake_req_has((int32_t)a)) { if (b) *(int32_t *)b = 0; return 0; }
    return REAL(sceNpWaitAsync, a, b, c, d, e, f, g, h);
}
IMPL(sceNpRegisterStateCallbackA)   // (cb, userdata)
{
    g_stateCb = (NpStateCallbackA)a; g_stateUd = (void *)b; g_stateFired = false;
    return REAL(sceNpRegisterStateCallbackA, a, b, c, d, e, f, g, h);
}
IMPL(sceNpRegisterNpReachabilityStateCallback) // (cb, userdata)
{
    g_reachCb = (NpReachCallback)a; g_reachUd = (void *)b; g_reachFired = false;
    return REAL(sceNpRegisterNpReachabilityStateCallback, a, b, c, d, e, f, g, h);
}
IMPL(sceNpCheckCallback)
{
    uint64_t r = REAL(sceNpCheckCallback, a, b, c, d, e, f, g, h);
    if (g_userId == -1) return r; // wait until the game itself tells us its user id
    if (g_stateCb && !g_stateFired) {
        g_stateFired = true;
        log_line("-> telling game: user 0x%x SIGNED IN as %s", user_id(), g_name);
        g_stateCb(user_id(), NP_STATE_SIGNED_IN, g_stateUd);
    }
    if (g_reachCb && !g_reachFired) {
        g_reachFired = true;
        log_line("-> telling game: network REACHABLE");
        g_reachCb(user_id(), NP_REACHABILITY_REACHABLE, g_reachUd);
    }
    return r;
}


// ---------------------------------------------------------------- matchmaking (Matching2)
// The game creates its context with Sony's library (valid id), but starting it
// would contact Sony. FounderNet starts it instead and tells the game "started".
#define M2_CTX_EVENT_STARTED 0x6F02
#define M2_CTX_EVENT_STOPPED 0x6F03
#define M2_CAUSE_CONTEXT_ACTION 11
#define FN_SERVER_ID 1
typedef void (*M2ContextCb)(uint16_t ctxId, uint16_t event, uint8_t cause, int32_t err, void *ud);
static M2ContextCb g_m2Cb; static void *g_m2Ud;

typedef struct { uint16_t ctx; uint16_t event; } M2Pending;
static void *m2_event_thread(void *arg)
{
    M2Pending p = *(M2Pending *)arg;
    sceKernelUsleep(100000); // let ContextStart return to the game first, like the real library
    if (g_m2Cb) {
        log_line("-> telling game: matchmaking context %u event 0x%x", p.ctx, p.event);
        g_m2Cb(p.ctx, p.event, M2_CAUSE_CONTEXT_ACTION, 0, g_m2Ud);
    } else {
        log_line("!! no matchmaking callback registered; cannot send event 0x%x", p.event);
    }
    scePthreadExit(NULL);
    return NULL;
}
static void m2_send_event(uint16_t ctx, uint16_t event)
{
    static M2Pending slots[8]; static int next;
    M2Pending *p = &slots[next++ & 7];
    p->ctx = ctx; p->event = event;
    OrbisPthread t;
    scePthreadCreate(&t, NULL, m2_event_thread, p, "fn_m2ev");
}
static void wrap_m2_context(uint16_t ctx, uint16_t ev, uint8_t cause, int32_t err, void *ud)
{
    log_line("<- Sony matchmaking context event to game: ctx=%u event=0x%x cause=%u error=0x%x", ctx, ev, cause, (uint32_t)err);
    if (g_m2Cb) g_m2Cb(ctx, ev, cause, err, ud);
}
IMPL(sceNpMatching2RegisterContextCallback) // (cb, userdata)
{
    g_m2Cb = (M2ContextCb)a; g_m2Ud = (void *)b;
    log_line("matchmaking callback registered: 0x%llx (wrapped)", (unsigned long long)a);
    return REAL(sceNpMatching2RegisterContextCallback, a ? (uint64_t)&wrap_m2_context : 0, b, c, d, e, f, g, h);
}
IMPL(sceNpMatching2ContextStart)            // (ctxId, timeout)
{
    m2_send_event((uint16_t)a, M2_CTX_EVENT_STARTED);
    return 0;
}
IMPL(sceNpMatching2ContextStop)             // (ctxId)
{
    m2_send_event((uint16_t)a, M2_CTX_EVENT_STOPPED);
    return 0;
}
IMPL(sceNpMatching2GetServerId)             // (ctxId, u16* serverId)
{
    if (b) *(uint16_t *)b = FN_SERVER_ID;
    return 0;
}

// ---- Matching2 requests answered by FounderNet ----
// Request results go to the game's request callback: the one in the call's own
// optParam, or else the context's default (sceNpMatching2SetDefaultRequestOptParam).
#define M2_REQ_EVENT_GET_WORLD_INFO_LIST 0x0002
#define FN_WORLD_ID 1
typedef void (*M2RequestCb)(uint16_t ctx, uint32_t reqId, uint16_t event, int32_t err, const void *data, void *arg);
typedef struct { M2RequestCb cb; void *arg; uint32_t timeout; uint16_t appId; uint8_t pad[2]; } M2RequestOptParam;
typedef struct M2World { struct M2World *next; uint32_t worldId; uint32_t lobbiesNum; uint32_t maxLobbyMembersNum;
                         uint32_t lobbyMembersNum; uint32_t roomsNum; uint32_t roomMembersNum; uint8_t pad[3]; } M2World;
typedef struct { M2World *world; uint64_t worldNum; } M2GetWorldInfoListResponse;

#define M2_MAX_CTX 8
static M2RequestOptParam g_m2DefaultOpt[M2_MAX_CTX];
static uint32_t g_m2NextReq = 1;

typedef struct { uint16_t ctx; uint32_t reqId; uint16_t event; M2RequestOptParam opt; const void *data; } M2Reply;
static void *m2_reply_thread(void *arg)
{
    M2Reply r = *(M2Reply *)arg;
    sceKernelUsleep(50000); // reply after the call returns, like a real server round trip
    if (r.opt.cb) {
        log_line("-> answering request %u (event 0x%x) for context %u", r.reqId, r.event, r.ctx);
        r.opt.cb(r.ctx, r.reqId, r.event, 0, r.data, r.opt.arg);
    } else {
        log_line("!! no request callback for request %u (event 0x%x)", r.reqId, r.event);
    }
    scePthreadExit(NULL);
    return NULL;
}
// Give the request an id, write it to the game, and reply on another thread.
static uint32_t m2_reply(uint16_t ctx, uint16_t event, const void *optParam, uint32_t *assignedReqId, const void *data)
{
    static M2Reply slots[16]; static int next;
    uint32_t id = __atomic_fetch_add(&g_m2NextReq, 1, __ATOMIC_RELAXED);
    if (assignedReqId) *assignedReqId = id;
    M2Reply *r = &slots[next++ & 15];
    r->ctx = ctx; r->reqId = id; r->event = event; r->data = data;
    if (optParam && ((const M2RequestOptParam *)optParam)->cb) r->opt = *(const M2RequestOptParam *)optParam;
    else if (ctx < M2_MAX_CTX) r->opt = g_m2DefaultOpt[ctx];
    else memset(&r->opt, 0, sizeof(r->opt));
    OrbisPthread t;
    scePthreadCreate(&t, NULL, m2_reply_thread, r, "fn_m2req");
    return id;
}
IMPL(sceNpMatching2SetDefaultRequestOptParam) // (ctxId, const optParam*)
{
    uint16_t ctx = (uint16_t)a;
    if (b && ctx < M2_MAX_CTX) g_m2DefaultOpt[ctx] = *(const M2RequestOptParam *)b;
    return REAL(sceNpMatching2SetDefaultRequestOptParam, a, b, c, d, e, f, g, h);
}
IMPL(sceNpMatching2GetWorldInfoList) // (ctxId, const req*, const optParam*, u32* assignedReqId)
{
    static M2World world;
    static M2GetWorldInfoListResponse resp;
    memset(&world, 0, sizeof(world));
    world.worldId = FN_WORLD_ID;
    world.maxLobbyMembersNum = 64;
    resp.world = &world;
    resp.worldNum = 1;
    uint32_t id = m2_reply((uint16_t)a, M2_REQ_EVENT_GET_WORLD_INFO_LIST, (const void *)c, (uint32_t *)d, &resp);
    log_line("world list request %u: replying with 1 FounderNet world (id %d)", id, FN_WORLD_ID);
    return 0;
}

// ---- Rooms (hosting), answered locally for now (v0.5) ----
// Layouts match shadPS4's np_types2.h (sizes checked below).
typedef struct { uint16_t id; uint8_t pad[6]; uint8_t *data; uint64_t dataSize; } M2BinAttr;
typedef struct { uint64_t lastUpdate; uint16_t memberId; uint8_t pad[6]; M2BinAttr binAttr; } M2RoomBinAttrInternal;
typedef struct { uint64_t lastUpdate; M2BinAttr binAttr; } M2RoomMemberBinAttrInternal;
typedef struct {
    uint16_t maxSlot; uint8_t teamId; uint8_t pad[5]; uint32_t flags; uint32_t worldId; uint64_t lobbyId;
    void *roomPasswd; uint64_t *passwdSlotMask; void *groupConfig; uint64_t groupConfigs; void *joinGroupLabel;
    uint64_t *allowedUser; uint64_t allowedUsers; uint64_t *blockedUser; uint64_t blockedUsers;
    M2BinAttr *internalBinAttr; uint64_t internalBinAttrs;
    void *externalSearchIntAttr; uint64_t externalSearchIntAttrs;
    M2BinAttr *externalSearchBinAttr; uint64_t externalSearchBinAttrs;
    M2BinAttr *externalBinAttr; uint64_t externalBinAttrs;
    M2BinAttr *memberInternalBinAttr; uint64_t memberInternalBinAttrs;
    void *signalingParam;
} M2CreateJoinRoomRequestA;
typedef struct {
    uint16_t publicSlots, privateSlots, openPublicSlots, openPrivateSlots, maxSlot, serverId;
    uint32_t worldId; uint64_t lobbyId; uint64_t roomId; uint64_t passwdSlotMask; uint64_t joinedSlotMask;
    void *roomGroup; uint64_t roomGroups; uint32_t flags; uint8_t pad[4];
    M2RoomBinAttrInternal *internalBinAttr; uint64_t internalBinAttrs;
} M2RoomDataInternal;
typedef struct M2MemberA {
    struct M2MemberA *next; uint64_t joinDate;
    uint64_t accountId; int32_t platform; uint8_t ppad[4];
    NpOnlineId onlineId; uint8_t pad[4];
    uint16_t memberId; uint8_t teamId; uint8_t natType; uint32_t flags;
    void *roomGroup; M2RoomMemberBinAttrInternal *binAttr; uint64_t binAttrs;
} M2MemberA;
typedef struct { M2MemberA *members; uint64_t membersNum; M2MemberA *me; M2MemberA *owner; } M2MemberListA;
typedef struct { M2RoomDataInternal *roomData; M2MemberListA members; } M2CreateJoinRoomResponseA;
_Static_assert(sizeof(M2CreateJoinRoomRequestA) == 184, "request size");
_Static_assert(sizeof(M2RoomDataInternal) == 88, "room data size");
_Static_assert(sizeof(M2MemberA) == 88, "member size");
_Static_assert(sizeof(M2BinAttr) == 24, "bin attr size");

#define M2_EV_CREATE_JOIN_ROOM_A   0x7101
#define M2_EV_SET_ROOM_DATA_EXT    0x0004
#define M2_EV_SET_USER_INFO        0x0007
#define M2_EV_LEAVE_ROOM           0x0103
#define M2_EV_SET_ROOM_DATA_INT    0x0109
#define M2_EV_SET_MEMBER_DATA_INT  0x010B
#define M2_MEMBER_FLAG_OWNER       0x80000000u
#define M2_NAT_TYPE2               2

static M2RoomDataInternal g_room;
static M2MemberA g_me;
static M2CreateJoinRoomResponseA g_createResp;
static uint64_t g_roomId;

static uint8_t *dup_bytes(const uint8_t *src, uint64_t n)
{
    if (!src || !n) return NULL;
    uint8_t *d = (uint8_t *)malloc(n);
    if (d) memcpy(d, src, n);
    return d;
}

IMPL(sceNpMatching2CreateJoinRoomA) // (ctxId, const req*, const optParam*, u32* assignedReqId)
{
    const M2CreateJoinRoomRequestA *rq = (const M2CreateJoinRoomRequestA *)b;
    uint64_t now = sceKernelGetProcessTime();
    g_roomId = (g_accountId & 0xFFFFFFFFull) << 16 | (now & 0xFFFF);
    memset(&g_room, 0, sizeof(g_room));
    memset(&g_me, 0, sizeof(g_me));
    uint16_t slots = rq && rq->maxSlot ? rq->maxSlot : 4;
    g_room.maxSlot = slots;
    g_room.publicSlots = slots;
    g_room.openPublicSlots = slots - 1;
    g_room.serverId = FN_SERVER_ID;
    g_room.worldId = rq && rq->worldId ? rq->worldId : FN_WORLD_ID;
    g_room.lobbyId = rq ? rq->lobbyId : 0;
    g_room.roomId = g_roomId;
    g_room.joinedSlotMask = 1;
    g_room.flags = rq ? rq->flags : 0;
    // Keep the room's internal attributes the game set, so it can read them back.
    if (rq && rq->internalBinAttr && rq->internalBinAttrs) {
        g_room.internalBinAttrs = rq->internalBinAttrs;
        g_room.internalBinAttr = (M2RoomBinAttrInternal *)calloc(rq->internalBinAttrs, sizeof(M2RoomBinAttrInternal));
        for (uint64_t i = 0; g_room.internalBinAttr && i < rq->internalBinAttrs; i++) {
            M2RoomBinAttrInternal *o = &g_room.internalBinAttr[i];
            o->lastUpdate = now; o->memberId = 1;
            o->binAttr.id = rq->internalBinAttr[i].id;
            o->binAttr.dataSize = rq->internalBinAttr[i].dataSize;
            o->binAttr.data = dup_bytes(rq->internalBinAttr[i].data, rq->internalBinAttr[i].dataSize);
        }
    }
    g_me.joinDate = now;
    g_me.accountId = g_accountId;
    g_me.platform = 3; // PS4
    strncpy(g_me.onlineId.data, g_name, NP_ONLINEID_MAX);
    g_me.memberId = 1;
    g_me.teamId = rq ? rq->teamId : 0;
    g_me.natType = M2_NAT_TYPE2;
    g_me.flags = M2_MEMBER_FLAG_OWNER;
    if (rq && rq->memberInternalBinAttr && rq->memberInternalBinAttrs) {
        g_me.binAttrs = rq->memberInternalBinAttrs;
        g_me.binAttr = (M2RoomMemberBinAttrInternal *)calloc(rq->memberInternalBinAttrs, sizeof(M2RoomMemberBinAttrInternal));
        for (uint64_t i = 0; g_me.binAttr && i < rq->memberInternalBinAttrs; i++) {
            g_me.binAttr[i].lastUpdate = now;
            g_me.binAttr[i].binAttr.id = rq->memberInternalBinAttr[i].id;
            g_me.binAttr[i].binAttr.dataSize = rq->memberInternalBinAttr[i].dataSize;
            g_me.binAttr[i].binAttr.data = dup_bytes(rq->memberInternalBinAttr[i].data, rq->memberInternalBinAttr[i].dataSize);
        }
    }
    // Register the room on the FounderNet server so other consoles can find it.
    {
        FnBinAttr mem[8], intl[8], ext[8];
        uint32_t nm = 0, ni = 0, ne = 0;
        for (uint64_t i = 0; rq && rq->memberInternalBinAttr && i < rq->memberInternalBinAttrs && nm < 8; i++, nm++)
            mem[nm] = (FnBinAttr){ rq->memberInternalBinAttr[i].id, rq->memberInternalBinAttr[i].data, rq->memberInternalBinAttr[i].dataSize };
        for (uint64_t i = 0; rq && rq->internalBinAttr && i < rq->internalBinAttrs && ni < 8; i++, ni++)
            intl[ni] = (FnBinAttr){ rq->internalBinAttr[i].id, rq->internalBinAttr[i].data, rq->internalBinAttr[i].dataSize };
        for (uint64_t i = 0; rq && rq->externalBinAttr && i < rq->externalBinAttrs && ne < 8; i++, ne++)
            ext[ne] = (FnBinAttr){ rq->externalBinAttr[i].id, rq->externalBinAttr[i].data, rq->externalBinAttr[i].dataSize };
        const int32_t *sig = rq ? (const int32_t *)rq->signalingParam : NULL;
        FnCreateRoom cr = { slots, g_me.teamId, g_room.worldId, g_room.flags, g_room.lobbyId,
                            mem, nm, intl, ni, ext, ne,
                            sig != NULL, sig ? (uint32_t)sig[0] : 0, sig ? (uint32_t)sig[1] : 0, sig ? *(const uint16_t *)(sig + 2) : 0 };
        uint64_t srvRoom; uint32_t srvMember;
        if (fn_net_create_room(&cr, &srvRoom, &srvMember)) {
            g_roomId = g_room.roomId = srvRoom;
            g_me.memberId = (uint16_t)srvMember;
            log_line("room 0x%llx registered on the FounderNet server (member %u, signaling type %u)",
                     (unsigned long long)srvRoom, srvMember, cr.sigType);
        } else {
            log_line("server not available: room is local only");
        }
    }
    g_createResp.roomData = &g_room;
    g_createResp.members.members = &g_me;
    g_createResp.members.membersNum = 1;
    g_createResp.members.me = &g_me;
    g_createResp.members.owner = &g_me;
    log_line("create room: maxSlot=%u world=%u flags=0x%x internalAttrs=%llu externalAttrs=%llu searchInt=%llu searchBin=%llu memberAttrs=%llu",
             slots, g_room.worldId, g_room.flags,
             (unsigned long long)(rq ? rq->internalBinAttrs : 0), (unsigned long long)(rq ? rq->externalBinAttrs : 0),
             (unsigned long long)(rq ? rq->externalSearchIntAttrs : 0), (unsigned long long)(rq ? rq->externalSearchBinAttrs : 0),
             (unsigned long long)(rq ? rq->memberInternalBinAttrs : 0));
    uint32_t id = m2_reply((uint16_t)a, M2_EV_CREATE_JOIN_ROOM_A, (const void *)c, (uint32_t *)d, &g_createResp);
    log_line("room 0x%llx ready (request %u); you are the owner", (unsigned long long)g_roomId, id);
    return 0;
}
// Room updates a host sends: accept them (local room for now) so the game carries on.
#define M2_ACCEPT(fn, ev, what)                                                         \
    IMPL(fn) {                                                                          \
        uint32_t id = m2_reply((uint16_t)a, ev, (const void *)c, (uint32_t *)d, NULL);  \
        log_line(what " accepted (request %u)", id);                                   \
        return 0;                                                                       \
    }
M2_ACCEPT(sceNpMatching2SetRoomDataExternal, M2_EV_SET_ROOM_DATA_EXT, "set room data (external)")
M2_ACCEPT(sceNpMatching2SetRoomDataInternal, M2_EV_SET_ROOM_DATA_INT, "set room data (internal)")
M2_ACCEPT(sceNpMatching2SetRoomMemberDataInternal, M2_EV_SET_MEMBER_DATA_INT, "set member data")
M2_ACCEPT(sceNpMatching2SetUserInfo, M2_EV_SET_USER_INFO, "set user info")
IMPL(sceNpMatching2LeaveRoom)
{
    static uint64_t leftRoom;
    leftRoom = g_roomId;
    fn_net_leave_room(g_roomId);
    uint32_t id = m2_reply((uint16_t)a, M2_EV_LEAVE_ROOM, (const void *)c, (uint32_t *)d, &leftRoom);
    log_line("leave room 0x%llx (request %u)", (unsigned long long)g_roomId, id);
    return 0;
}

// ---- Network info the game checks before connecting (v0.5.1) ----
// Sony fills these from its own servers; without PSN they can come back blank.
// Log the real values, and only if they are blank give the game usable ones.
#define FN_NAT_TYPE2 2
typedef struct { uint64_t size; uint32_t localAddr; uint32_t mappedAddr; int32_t natStatus; uint32_t pad; } SigNetInfo;
typedef struct { uint32_t size; int32_t stunStatus; int32_t natType; uint32_t mappedAddr; } NetCtlNatInfo;
_Static_assert(sizeof(SigNetInfo) == 0x18, "signaling net info size");
_Static_assert(sizeof(NetCtlNatInfo) == 0x10, "netctl nat info size");
static uint32_t g_localAddr; // network byte order, learned from the real calls

static void ip_str(uint32_t nbo, char *out)
{
    const uint8_t *b = (const uint8_t *)&nbo;
    snprintf(out, 16, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

IMPL(sceNpSignalingGetLocalNetInfo) // (ctxId, SigNetInfo*)
{
    uint64_t r = REAL(sceNpSignalingGetLocalNetInfo, a, b, c, d, e, f, g, h);
    SigNetInfo *ni = (SigNetInfo *)b;
    if (!ni) return r;
    char l[16], m[16];
    ip_str(ni->localAddr, l); ip_str(ni->mappedAddr, m);
    log_line("signaling net info (Sony): ret=0x%x local=%s mapped=%s natStatus=%d", (uint32_t)r, l, m, ni->natStatus);
    if (ni->localAddr) g_localAddr = ni->localAddr;
    if ((int32_t)r == 0 && (ni->mappedAddr == 0 || ni->natStatus == 0)) {
        if (ni->mappedAddr == 0) ni->mappedAddr = ni->localAddr;
        if (ni->natStatus == 0) ni->natStatus = FN_NAT_TYPE2;
        ip_str(ni->mappedAddr, m);
        log_line("-> FIXED signaling net info: mapped=%s natStatus=%d", m, ni->natStatus);
    }
    return r;
}
IMPL(sceNetCtlGetNatInfo) // (NetCtlNatInfo*)
{
    uint64_t r = REAL(sceNetCtlGetNatInfo, a, b, c, d, e, f, g, h);
    NetCtlNatInfo *ni = (NetCtlNatInfo *)a;
    if (!ni) return r;
    char m[16];
    ip_str(ni->mappedAddr, m);
    log_line("netctl NAT info (Sony): ret=0x%x stun=%d natType=%d mapped=%s", (uint32_t)r, ni->stunStatus, ni->natType, m);
    if ((int32_t)r == 0 && (ni->stunStatus == 0 || ni->natType == 0 || ni->mappedAddr == 0)) {
        ni->stunStatus = 1;
        if (ni->natType == 0) ni->natType = FN_NAT_TYPE2;
        if (ni->mappedAddr == 0) ni->mappedAddr = g_localAddr;
        ip_str(ni->mappedAddr, m);
        log_line("-> FIXED netctl NAT info: stun=1 natType=%d mapped=%s", ni->natType, m);
    }
    return r;
}

// ---- Watch events Sony's libraries send INTO the game (v0.5.2) ----
// We register our own wrapper with Sony's library; it logs each event and then
// calls the game's real callback with exactly the same arguments.
typedef void (*Cb5)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
static Cb5 g_gameSigHandler, g_gameRoomEvCb, g_gameM2SigCb;

static void wrap_sig_handler(uint64_t ctx, uint64_t conn, uint64_t ev, uint64_t err, uint64_t arg, uint64_t x)
{
    log_line("<- Sony signaling event to game: ctx=%u conn=%u event=%d error=0x%x",
             (uint32_t)ctx, (uint32_t)conn, (int32_t)ev, (uint32_t)err);
    if (g_gameSigHandler) g_gameSigHandler(ctx, conn, ev, err, arg, x);
}
static void wrap_room_event(uint64_t ctx, uint64_t room, uint64_t ev, uint64_t data, uint64_t arg, uint64_t x)
{
    log_line("<- Sony room event to game: ctx=%u room=0x%llx event=0x%x data=0x%llx",
             (uint16_t)ctx, (unsigned long long)room, (uint16_t)ev, (unsigned long long)data);
    if (g_gameRoomEvCb) g_gameRoomEvCb(ctx, room, ev, data, arg, x);
}
static void wrap_m2_signaling(uint64_t ctx, uint64_t room, uint64_t member, uint64_t ev, uint64_t err, uint64_t arg)
{
    log_line("<- Sony matchmaking-signaling event to game: ctx=%u room=0x%llx member=%u event=0x%x error=0x%x",
             (uint16_t)ctx, (unsigned long long)room, (uint16_t)member, (uint16_t)ev, (uint32_t)err);
    if (g_gameM2SigCb) g_gameM2SigCb(ctx, room, member, ev, err, arg);
}
IMPL(sceNpSignalingCreateContextA) // (userId, handler, arg, ctxId*)
{
    g_gameSigHandler = (Cb5)b;
    log_line("signaling context: game handler 0x%llx wrapped", (unsigned long long)b);
    return REAL(sceNpSignalingCreateContextA, a, b ? (uint64_t)&wrap_sig_handler : 0, c, d, e, f, g, h);
}
IMPL(sceNpMatching2RegisterRoomEventCallback) // (ctxId, cb, arg)
{
    g_gameRoomEvCb = (Cb5)b;
    return REAL(sceNpMatching2RegisterRoomEventCallback, a, b ? (uint64_t)&wrap_room_event : 0, c, d, e, f, g, h);
}
IMPL(sceNpMatching2RegisterSignalingCallback) // (ctxId, cb, arg)
{
    g_gameM2SigCb = (Cb5)b;
    return REAL(sceNpMatching2RegisterSignalingCallback, a, b ? (uint64_t)&wrap_m2_signaling : 0, c, d, e, f, g, h);
}

// ---- PSN web API (v0.5.4): log which Sony web endpoints the game calls ----
// PSN session requests (sdk:sessionInvitation) can't reach Sony, so FounderNet
// answers them: HTTP 200 with a session id. Other web requests go to Sony as before.
typedef struct { int32_t httpStatus; int32_t pad; char *errObj; uint64_t errObjSize; uint64_t responseDataSize; } WebRespInfo;
typedef struct { int64_t id; int32_t status; char body[160]; uint32_t len, pos; } FakeWeb;
#define MAX_FAKE_WEB 16
static FakeWeb g_fakeWeb[MAX_FAKE_WEB];
static char g_sessionId[48];

static FakeWeb *fake_web(int64_t id)
{
    for (int i = 0; i < MAX_FAKE_WEB; i++) if (g_fakeWeb[i].id == id && id) return &g_fakeWeb[i];
    return NULL;
}
IMPL(sceNpWebApiCreateRequest) // (userCtxId, apiGroup*, path*, method, contentParam*, s64* requestId)
{
    uint64_t r = REAL(sceNpWebApiCreateRequest, a, b, c, d, e, f, g, h);
    static const char *methods[] = { "GET", "POST", "PUT", "DELETE", "PATCH" };
    const char *grp = b ? (const char *)b : "", *path = c ? (const char *)c : "";
    log_line("web API request: %s %s %s -> 0x%x", (uint32_t)d < 5 ? methods[(uint32_t)d] : "?", grp, path, (uint32_t)r);
    if ((int32_t)r == 0 && f) { // no PSN: FounderNet answers every web request
        static int next;
        FakeWeb *w = &g_fakeWeb[next++ % MAX_FAKE_WEB];
        memset(w, 0, sizeof(*w));
        w->id = *(int64_t *)f;
        w->status = 200;
        if (strncmp(grp, "sdk:sessionInvitation", 21) == 0 && (uint32_t)d == 1 && strcmp(path, "/v1/sessions") == 0) { // create session
            uint64_t t = sceKernelGetProcessTime();
            snprintf(g_sessionId, sizeof(g_sessionId), "%08x-fn00-4000-8000-%012llx",
                     (uint32_t)(g_accountId >> 32), (unsigned long long)(t & 0xFFFFFFFFFFFFull));
            w->len = snprintf(w->body, sizeof(w->body), "{\"sessionId\":\"%s\"}", g_sessionId);
        } else if ((uint32_t)d == 2 || (uint32_t)d == 3) { // PUT/DELETE: 204 No Content
            w->status = 204;
        } else {
            w->len = snprintf(w->body, sizeof(w->body), "{}");
        }
        log_line("-> FounderNet will answer this request (id 0x%llx)", (unsigned long long)w->id);
    }
    return r;
}
IMPL(sceNpWebApiSendRequest2) // (s64 requestId, data*, size, WebRespInfo*)
{
    FakeWeb *w = fake_web((int64_t)a);
    if (!w) return REAL(sceNpWebApiSendRequest2, a, b, c, d, e, f, g, h);
    WebRespInfo *ri = (WebRespInfo *)d;
    if (ri) { ri->httpStatus = w->status; ri->responseDataSize = w->len; ri->errObjSize = 0; }
    log_line("-> answered request 0x%llx: HTTP %d %s", (unsigned long long)a, w->status, w->body);
    return 0;
}
IMPL(sceNpWebApiGetHttpStatusCode) // (s64 requestId, s32*)
{
    FakeWeb *w = fake_web((int64_t)a);
    if (!w) return REAL(sceNpWebApiGetHttpStatusCode, a, b, c, d, e, f, g, h);
    if (b) *(int32_t *)b = w->status;
    return 0;
}
IMPL(sceNpWebApiReadData) // (s64 requestId, buf*, size) -> bytes read
{
    FakeWeb *w = fake_web((int64_t)a);
    if (!w) return REAL(sceNpWebApiReadData, a, b, c, d, e, f, g, h);
    uint32_t n = w->len - w->pos;
    if (n > (uint32_t)c) n = (uint32_t)c;
    if (n && b) memcpy((void *)b, w->body + w->pos, n);
    w->pos += n;
    return n;
}

// ---------------------------------------------------------------- installing hooks
// Libraries can load after the plugin starts (the game loads matchmaking later),
// so a background thread keeps looking for them.
static int find_loaded_module(const char *lib)
{
    OrbisKernelModule mods[256];
    size_t count = 0;
    if (sceKernelGetModuleList(mods, 256, &count) != 0) return -1;
    for (size_t i = 0; i < count; i++) {
        OrbisKernelModuleInfo info;
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        if (sceKernelGetModuleInfo(mods[i], &info) == 0 && strcmp(info.name, lib) == 0)
            return (int)mods[i];
    }
    return -1;
}

static int install_for_lib(const char *lib, int handle)
{
    int ok = 0, missing = 0;
    for (size_t i = 0; i < sizeof(g_hooks) / sizeof(g_hooks[0]); i++) {
        HookEntry *e = &g_hooks[i];
        if (e->installed || strcmp(e->lib, lib) != 0) continue;
        void *addr = NULL;
        if (sceKernelDlsym(handle, e->name, &addr) != 0 || addr == NULL) {
            log_line("  missing: %s", e->name);
            missing++;
            e->installed = -1;
            continue;
        }
        char why[96] = "";
        if (fn_hook_install(e->detour, (uint64_t)addr, e->hook, why, sizeof(why)) != 0) {
            log_line("  SKIPPED (unsafe to hook): %s: %s", e->name, why);
            e->installed = -1;
            missing++;
            continue;
        }
        e->installed = 1;
        ok++;
    }
    log_line("%s (handle 0x%x): %d hooks installed, %d missing/skipped", lib, handle, ok, missing);
    return ok;
}

static const char *g_libs[] = { "libSceNpManager.sprx", "libSceNpMatching2.sprx", "libSceNpSignaling.sprx", "libSceNetCtl.sprx", "libSceNet.sprx", "libSceNpWebApi.sprx" };
#define FN_NLIBS ((int)(sizeof(g_libs) / sizeof(g_libs[0])))
static bool g_libDone[FN_NLIBS];

static bool scan_libs(void)
{
    bool all = true;
    for (int i = 0; i < FN_NLIBS; i++) {
        if (g_libDone[i]) continue;
        int h = find_loaded_module(g_libs[i]);
        if (h >= 0) { install_for_lib(g_libs[i], h); g_libDone[i] = true; }
        else all = false;
    }
    return all;
}


// Hook sceSysmoduleLoadModule so hooks go in the moment the game loads a
// library, before the game can call anything in it.
static FnHook Detour_sysmod;
static uint64_t sysmod_hook(uint64_t a, uint64_t b, uint64_t c, uint64_t d,
                            uint64_t e, uint64_t f, uint64_t g, uint64_t h)
{
    uint64_t r = ((np_fn8_t)Detour_sysmod.stub)(a, b, c, d, e, f, g, h);
    log_line("game loaded system module 0x%x -> 0x%x", (uint32_t)a, (uint32_t)r);
    scan_libs();
    return r;
}
static void hook_sysmodule(void)
{
    int h = find_loaded_module("libSceSysmodule.sprx");
    void *addr = NULL;
    if (h < 0 || sceKernelDlsym(h, "sceSysmoduleLoadModule", &addr) != 0 || !addr) {
        log_line("note: could not hook sceSysmoduleLoadModule (using timer only)");
        return;
    }
    char why[96] = "";
    if (fn_hook_install(&Detour_sysmod, (uint64_t)addr, (void *)&sysmod_hook, why, sizeof(why)) != 0) {
        log_line("note: could not hook sceSysmoduleLoadModule (%s); using timer only", why);
        return;
    }
    log_line("watching sceSysmoduleLoadModule");
}

static void *watch_thread(void *arg)
{
    // Check every 250 ms for 10 minutes for libraries the game loads later.
    for (int i = 0; i < 2400 && !scan_libs(); i++) sceKernelUsleep(250000);
    for (int i = 0; i < FN_NLIBS; i++)
        if (!g_libDone[i]) log_line("note: %s never loaded by this game", g_libs[i]);
    scePthreadExit(NULL);
    return NULL;
}

// ---------------------------------------------------------------- config
static char g_server[96];
static char g_password[40];

// Reads "key=value" from the config text into out (up to max-1 chars).
static bool cfg_get(const char *buf, const char *key, char *out, int max)
{
    char k[24]; snprintf(k, sizeof(k), "\n%s=", key);
    const char *p = strstr(buf, k);
    if (!p) return false;
    p += strlen(k);
    int len = 0;
    while (p[len] && p[len] != '\r' && p[len] != '\n' && p[len] != ' ' && len < max - 1) { out[len] = p[len]; len++; }
    out[len] = 0;
    return len > 0;
}

static void load_config(void)
{
    char buf[1024] = "\n";
    int n = 0;
    int fd = sceKernelOpen(FN_CONFIG, 0x0000, 0); // O_RDONLY
    if (fd >= 0) {
        n = sceKernelRead(fd, buf + 1, sizeof(buf) - 2);
        sceKernelClose(fd);
        if (n < 0) n = 0;
        buf[n + 1] = 0;
    } else {
        fd = sceKernelOpen(FN_CONFIG, 0x0001 | 0x0200, 0777); // create a starter file
        if (fd >= 0) {
            const char *t = "# FounderNet settings\n# Your online name: 3-16 letters, digits, - or _\nname=FN_Player\n"
                            "# FounderNet server address (host or host:port)\nserver=\n";
            sceKernelWrite(fd, t, strlen(t));
            sceKernelClose(fd);
        }
    }
    char tmp[NP_ONLINEID_MAX + 1];
    if (cfg_get(buf, "name", tmp, sizeof(tmp)) && strlen(tmp) >= 3) strcpy(g_name, tmp);
    cfg_get(buf, "server", g_server, sizeof(g_server));
    if (!cfg_get(buf, "password", g_password, sizeof(g_password))) {
        // First run with a server: make a random password for this console and save it.
        uint64_t x = sceKernelGetProcessTime() ^ (uint64_t)(uintptr_t)&x ^ 0x9E3779B97F4A7C15ull;
        for (int i = 0; i < 2; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; }
        snprintf(g_password, sizeof(g_password), "fn%016llx", (unsigned long long)x);
        fd = sceKernelOpen(FN_CONFIG, 0x0001 | 0x0008, 0777); // append
        if (fd >= 0) {
            char line[80];
            int l = snprintf(line, sizeof(line), "\n# Server account password (made automatically, keep it)\npassword=%s\n", g_password);
            sceKernelWrite(fd, line, l);
            sceKernelClose(fd);
        }
    }
}

static uint64_t name_to_account_id(const char *s)
{
    uint64_t h = 1469598103934665603ULL; // FNV-1a, stable per name
    while (*s) { h ^= (uint8_t)*s++; h *= 1099511628211ULL; }
    return h | 1;
}

// ---------------------------------------------------------------- plugin entry
int32_t attr_public plugin_load(int32_t argc, const char *argv[])
{
    final_printf("[FounderNet] v" FN_VERSION " loading\n");
    if (sys_sdk_proc_info(&g_proc) != 0) strcpy(g_proc.titleid, "UNKNOWN");
    scePthreadMutexInit(&g_lock, NULL, "fn_log");

    // Games run in a sandbox where /data is not the real /data, so step out of
    // it (GoldHEN SDK) to open our files, then step back in.
    struct jailbreak_backup jb;
    int jbr = sys_sdk_jailbreak(&jb);
    sceKernelMkdir(FN_DIR, 0777);
    sceKernelMkdir(FN_LOGDIR, 0777);
    char path[128];
    snprintf(path, sizeof(path), FN_LOGDIR "/%s.log", g_proc.titleid);
    g_logFd = sceKernelOpen(path, 0x0001 | 0x0200 | 0x0008, 0777); // append
    load_config();
    if (jbr == 0) sys_sdk_unjailbreak(&jb);

    g_accountId = name_to_account_id(g_name);
    log_line("==== FounderNet v" FN_VERSION " | %s | %s v%s | name=%s ====",
             g_proc.titleid, g_proc.name, g_proc.version, g_name);
    if (jbr != 0) log_line("warning: sandbox escape failed (0x%x)", jbr);

    Notify("cxml://psnotification/tex_icon_system", "FounderNet v" FN_VERSION ": signed in as %s", g_name);

    if (g_server[0]) fn_net_start(g_server, g_name, g_password, g_proc.titleid);
    else log_line("server: none set (add server= to config.ini), rooms stay local");

    if (!scan_libs()) {
        hook_sysmodule();
        OrbisPthread t;
        scePthreadCreate(&t, NULL, watch_thread, NULL, "fn_watch");
    }
    return 0;
}

int32_t attr_public plugin_unload(int32_t argc, const char *argv[])
{
    for (size_t i = 0; i < sizeof(g_hooks) / sizeof(g_hooks[0]); i++)
        if (g_hooks[i].installed == 1) fn_hook_remove(g_hooks[i].detour);
    log_line("==== unloaded ====");
    if (g_logFd >= 0) sceKernelClose(g_logFd);
    return 0;
}

s32 attr_module_hidden module_start(s64 argc, const void *args) { return 0; }
s32 attr_module_hidden module_stop(s64 argc, const void *args) { return 0; }
