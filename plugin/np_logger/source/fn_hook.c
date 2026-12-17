// FounderNet safe function hooking.
//
// GoldHEN's Detour copies a function's first instructions into a stub as raw
// bytes. Instructions that address memory relative to themselves (RIP-relative
// loads, relative jumps/calls) then point at the wrong place, which silently
// broke sceNpMatching2Initialize and crashed Portal Knights. This version:
//   * places the stub within +-2 GB of the function,
//   * rewrites RIP-relative operands and relative branches for the new address,
//   * refuses to hook (and reports why) anything it cannot move safely.
//
// Part of FounderNet. License: GPL-3.0.

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <orbis/libkernel.h>
#include "HDE64.h"
#include "fn_hook.h"

#define PROT_RWX   0x07
#define MAP_ANON_PRIVATE (0x1000 | 0x0002)
#define POOL_SIZE  0x10000
#define NEAR_LIMIT 0x7FF00000LL

static uint8_t *g_pool;
static size_t g_poolUsed;

static int64_t dist(uint64_t a, uint64_t b) { return (int64_t)(a - b); }
static int near_to(uint64_t a, uint64_t b)
{
    int64_t d = dist(a, b);
    return d > -NEAR_LIMIT && d < NEAR_LIMIT;
}

// Allocate executable memory within +-2 GB of `target`.
static uint8_t *alloc_near(uint64_t target, size_t size)
{
    size = (size + 15) & ~(size_t)15;
    if (g_pool && g_poolUsed + size <= POOL_SIZE && near_to((uint64_t)g_pool, target)) {
        uint8_t *p = g_pool + g_poolUsed;
        g_poolUsed += size;
        return p;
    }
    for (int i = 1; i <= 96; i++) {
        for (int dir = -1; dir <= 1; dir += 2) {
            uint64_t hint = ((target & ~0xFFFFULL) + (uint64_t)((int64_t)dir * i * 0x1000000LL));
            void *mem = NULL;
            if (sceKernelMmap((void *)hint, POOL_SIZE, PROT_RWX, MAP_ANON_PRIVATE, -1, 0, &mem) == 0 && mem) {
                if (near_to((uint64_t)mem, target)) {
                    g_pool = (uint8_t *)mem;
                    g_poolUsed = size;
                    return g_pool;
                }
                sceKernelMunmap(mem, POOL_SIZE);
            }
        }
    }
    return NULL;
}

static size_t imm_size(const hde64s *hs)
{
    if (hs->flags & F_IMM64) return 8;
    if (hs->flags & F_IMM32) return 4;
    if (hs->flags & F_IMM16) return 2;
    if (hs->flags & F_IMM8)  return 1;
    return 0;
}

static void put32(uint8_t *p, int32_t v) { memcpy(p, &v, 4); }

static void write_abs_jmp(uint8_t *at, uint64_t dest)
{
    // jmp qword ptr [rip+0] ; .quad dest
    at[0] = 0xFF; at[1] = 0x25; put32(at + 2, 0);
    memcpy(at + 6, &dest, 8);
}

int fn_hook_install(FnHook *h, uint64_t target, void *hookFn, char *why, size_t whyLen)
{
    memset(h, 0, sizeof(*h));
    uint8_t *src = (uint8_t *)target;

    // 1) Work out which whole instructions the 5-byte patch will cover.
    size_t covered = 0;
    hde64s ins[8];
    int n = 0;
    while (covered < 5) {
        if (n == 8) { snprintf(why, whyLen, "too many instructions"); return -1; }
        hde64_disasm(src + covered, &ins[n]);
        if (ins[n].flags & F_ERROR) { snprintf(why, whyLen, "cannot decode at +%zu", covered); return -1; }
        uint8_t op = ins[n].opcode;
        covered += ins[n].len;
        n++;
        // The function ends (ret / unconditional jmp) before 5 bytes: too short to patch.
        if (covered < 5 && (op == 0xC3 || op == 0xC2 || op == 0xE9 || op == 0xEB)) {
            snprintf(why, whyLen, "function shorter than 5 bytes");
            return -1;
        }
    }

    // 2) Stub (relocated instructions + jump back) and relay (jump to our hook), near the target.
    size_t stubCap = covered * 3 + 32 + 16;
    uint8_t *stub = alloc_near(target, stubCap);
    if (!stub) { snprintf(why, whyLen, "no memory within 2 GB"); return -1; }
    uint8_t *out = stub;
    size_t off = 0;

    for (int i = 0; i < n; i++) {
        const hde64s *hs = &ins[i];
        const uint8_t *in = src + off;
        uint64_t oldEnd = target + off + hs->len;
        uint8_t op = hs->opcode;

        if (hs->flags & F_RELATIVE) {
            if (hs->flags & F_PREFIX_ANY) { snprintf(why, whyLen, "prefixed branch at +%zu", off); return -1; }
            int64_t rel = (hs->flags & F_IMM8) ? (int8_t)hs->imm.imm8 : (int32_t)hs->imm.imm32;
            uint64_t dest = oldEnd + rel;
            if (op == 0xE8 || op == 0xE9) {           // call/jmp rel32
                out[0] = op;
                int64_t nr = dist(dest, (uint64_t)(out + 5));
                if (!near_to(dest, (uint64_t)(out + 5))) { snprintf(why, whyLen, "branch out of range"); return -1; }
                put32(out + 1, (int32_t)nr); out += 5;
            } else if (op == 0xEB) {                    // jmp rel8 -> jmp rel32
                out[0] = 0xE9;
                put32(out + 1, (int32_t)dist(dest, (uint64_t)(out + 5))); out += 5;
            } else if (op >= 0x70 && op <= 0x7F) {      // jcc rel8 -> jcc rel32
                out[0] = 0x0F; out[1] = (uint8_t)(0x80 | (op & 0x0F));
                put32(out + 2, (int32_t)dist(dest, (uint64_t)(out + 6))); out += 6;
            } else if (op == 0x0F && (hs->opcode2 & 0xF0) == 0x80) { // jcc rel32
                out[0] = 0x0F; out[1] = hs->opcode2;
                put32(out + 2, (int32_t)dist(dest, (uint64_t)(out + 6))); out += 6;
            } else {
                snprintf(why, whyLen, "unsupported branch 0x%02x at +%zu", op, off);
                return -1;
            }
        } else if ((hs->flags & F_MODRM) && hs->modrm_mod == 0 && hs->modrm_rm == 5) {
            // RIP-relative operand: keep the same absolute address from the new location.
            size_t dispAt = hs->len - imm_size(hs) - 4;
            int32_t disp; memcpy(&disp, in + dispAt, 4);
            uint64_t abs = oldEnd + (int64_t)disp;
            memcpy(out, in, hs->len);
            uint64_t newEnd = (uint64_t)out + hs->len;
            if (!near_to(abs, newEnd)) { snprintf(why, whyLen, "rip-relative out of range"); return -1; }
            put32(out + dispAt, (int32_t)dist(abs, newEnd));
            out += hs->len;
        } else {
            memcpy(out, in, hs->len);
            out += hs->len;
        }
        off += hs->len;
    }
    // Jump back to the rest of the original function.
    write_abs_jmp(out, target + covered);
    out += 14;
    // Relay: the 5-byte patch jumps here, and this jumps to our hook anywhere in memory.
    uint8_t *relay = out;
    write_abs_jmp(relay, (uint64_t)hookFn);

    // 3) Patch the function: jmp rel32 -> relay, pad the rest of the covered bytes with nops.
    memcpy(h->saved, src, covered);
    h->savedLen = covered;
    h->target = target;
    h->stub = stub;
    uint8_t patch[16];
    patch[0] = 0xE9;
    put32(patch + 1, (int32_t)dist((uint64_t)relay, target + 5));
    for (size_t i = 5; i < covered; i++) patch[i] = 0x90;
    sceKernelMprotect((void *)(target & ~0x3FFFULL), 0x8000, PROT_RWX);
    memcpy(src, patch, covered);
    h->installed = 1;
    return 0;
}

void fn_hook_remove(FnHook *h)
{
    if (!h->installed) return;
    sceKernelMprotect((void *)(h->target & ~0x3FFFULL), 0x8000, PROT_RWX);
    memcpy((void *)h->target, h->saved, h->savedLen);
    h->installed = 0;
}
