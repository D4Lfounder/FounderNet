// FounderNet NP Logger: Phase 1 GoldHEN plugin.
// Hooks the PS4's PSN (NP) system functions and logs every call, its
// arguments and its return value, then passes the call through unchanged.
// It changes NOTHING about how the game behaves; it only records.
//
// Log file: /data/FounderNet/logs/<TITLE_ID>.log  (copy it off with GoldHEN FTP)
//
// Part of FounderNet. License: GPL-2.0-or-later.

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdarg.h>

#include "plugin_common.h"
#include <orbis/libkernel.h>

attr_public const char *g_pluginName = "foundernet_np_logger";
attr_public const char *g_pluginDesc = "FounderNet: logs PSN (NP) calls for research";
attr_public const char *g_pluginAuth = "Here We Come Studio";
attr_public uint32_t g_pluginVersion = 0x00000102; // 1.02

#define LOG_DIR       "/data/FounderNet"
#define LOG_SUBDIR    "/data/FounderNet/logs"
#define LOG_DIR2      "/data/GoldHEN/FounderNet"   // backup location
#define LOG_FIRST_N   30    // log the first N calls of each function in full
#define LOG_EVERY_N   500   // after that, only every Nth call (stops per-frame spam)

static struct proc_info g_proc;
static int g_logFd = -1;
static OrbisPthreadMutex g_logLock;

static void log_line(const char *fmt, ...)
{
    if (g_logFd < 0) return;
    char buf[512];
    uint64_t t = sceKernelGetProcessTime(); // microseconds since process start
    int n = snprintf(buf, sizeof(buf), "[%llu.%03llu] ",
                     (unsigned long long)(t / 1000000), (unsigned long long)((t / 1000) % 1000));
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(buf) - 2) n = sizeof(buf) - 2;
    buf[n++] = '\n';
    scePthreadMutexLock(&g_logLock);
    sceKernelWrite(g_logFd, buf, n);
    scePthreadMutexUnlock(&g_logLock);
}

// Every NP function here takes integer or pointer arguments only. A hook that
// takes and forwards 8 such arguments passes through any function with up to 8
// (registers rdi..r9 plus 2 stack slots); unused ones are just ignored.
typedef uint64_t (*np_fn8_t)(uint64_t, uint64_t, uint64_t, uint64_t,
                             uint64_t, uint64_t, uint64_t, uint64_t);

typedef struct {
    const char *lib;
    const char *name;
    Detour *detour;
    void *hook;
    int installed;
} HookEntry;

#define NP_HOOK(fn)                                                                      \
    static Detour Detour_##fn;                                                           \
    static uint32_t Calls_##fn;                                                          \
    static uint64_t fn##_hook(uint64_t a, uint64_t b, uint64_t c, uint64_t d,            \
                              uint64_t e, uint64_t f, uint64_t g, uint64_t h)            \
    {                                                                                    \
        uint32_t n = __atomic_add_fetch(&Calls_##fn, 1, __ATOMIC_RELAXED);               \
        bool show = (n <= LOG_FIRST_N) || (n % LOG_EVERY_N == 0);                        \
        uint64_t r = Detour_Stub(&Detour_##fn, np_fn8_t, a, b, c, d, e, f, g, h);        \
        if (show)                                                                        \
            log_line(#fn " #%u (0x%llx, 0x%llx, 0x%llx, 0x%llx, 0x%llx, 0x%llx) -> 0x%x", \
                     n, (unsigned long long)a, (unsigned long long)b,                    \
                     (unsigned long long)c, (unsigned long long)d,                       \
                     (unsigned long long)e, (unsigned long long)f, (uint32_t)r);         \
        return r;                                                                        \
    }

#include "hooks_gen.h"

static int load_module(const char *lib)
{
    char path[128];
    snprintf(path, sizeof(path), "/system/common/lib/%s", lib);
    int h = (int)sceKernelLoadStartModule(path, 0, NULL, 0, NULL, NULL);
    if (h < 0) h = (int)sceKernelLoadStartModule(lib, 0, NULL, 0, NULL, NULL);
    log_line("module %s -> handle 0x%x", lib, h);
    return h;
}

static void install_hooks(void)
{
    const char *curLib = NULL;
    int handle = -1, ok = 0, missing = 0;
    for (size_t i = 0; i < sizeof(g_hooks) / sizeof(g_hooks[0]); i++) {
        HookEntry *e = &g_hooks[i];
        if (curLib == NULL || strcmp(curLib, e->lib) != 0) {
            curLib = e->lib;
            handle = load_module(curLib);
        }
        void *addr = NULL;
        if (handle < 0 || sceKernelDlsym(handle, e->name, &addr) != 0 || addr == NULL) {
            log_line("  missing: %s", e->name);
            missing++;
            continue;
        }
        Detour_Construct(e->detour, DetourMode_x32);
        Detour_DetourFunction(e->detour, (uint64_t)addr, e->hook);
        e->installed = 1;
        ok++;
    }
    log_line("hooks installed: %d, missing: %d", ok, missing);
}

int32_t attr_public plugin_load(int32_t argc, const char *argv[])
{
    final_printf("[FounderNet] %s v%x loading\n", g_pluginName, g_pluginVersion);
    NotifyStatic("cxml://psnotification/tex_icon_system", "FounderNet logger loaded");
    int pi = sys_sdk_proc_info(&g_proc);
    if (pi != 0) strcpy(g_proc.titleid, "UNKNOWN");
    scePthreadMutexInit(&g_logLock, NULL, "fn_log");
    char path[128];
    // Games run in a sandbox where /data is not the real /data. Step out of the
    // sandbox (GoldHEN SDK) just long enough to create and open the log file;
    // the open file keeps working after we step back in.
    struct jailbreak_backup jb;
    int jbr = sys_sdk_jailbreak(&jb);
    sceKernelMkdir(LOG_DIR, 0777);
    sceKernelMkdir(LOG_SUBDIR, 0777);
    snprintf(path, sizeof(path), LOG_SUBDIR "/%s.log", g_proc.titleid);
    g_logFd = sceKernelOpen(path, 0x0001 | 0x0200 | 0x0008, 0777); // O_WRONLY|O_CREAT|O_APPEND
    if (g_logFd < 0) {
        int err = g_logFd;
        sceKernelMkdir(LOG_DIR2, 0777);
        snprintf(path, sizeof(path), LOG_DIR2 "/%s.log", g_proc.titleid);
        g_logFd = sceKernelOpen(path, 0x0001 | 0x0200 | 0x0008, 0777);
        log_line("note: /data/FounderNet not writable (0x%x), using backup folder", err);
    }
    if (jbr == 0) sys_sdk_unjailbreak(&jb);
    else log_line("warning: sandbox escape failed (0x%x), log may be inside the game sandbox", jbr);
    Notify("cxml://psnotification/tex_icon_system", "FounderNet log: %s",
           g_logFd >= 0 ? path : "FAILED to open log file");
    if (pi != 0) log_line("warning: sys_sdk_proc_info failed (0x%x)", pi);
    log_line("==== FounderNet NP logger v1.02 | %s | %s v%s ====",
             g_proc.titleid, g_proc.name, g_proc.version);
    install_hooks();
    return 0;
}

int32_t attr_public plugin_unload(int32_t argc, const char *argv[])
{
    for (size_t i = 0; i < sizeof(g_hooks) / sizeof(g_hooks[0]); i++)
        if (g_hooks[i].installed) Detour_Destroy(g_hooks[i].detour);
    log_line("==== unloaded ====");
    if (g_logFd >= 0) sceKernelClose(g_logFd);
    return 0;
}

s32 attr_module_hidden module_start(s64 argc, const void *args) { return 0; }
s32 attr_module_hidden module_stop(s64 argc, const void *args) { return 0; }
