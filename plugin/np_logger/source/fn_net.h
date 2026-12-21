// FounderNet server client (shadNet protocol): account, login, rooms.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdint.h>
#include <stdbool.h>

void log_line(const char *fmt, ...);

typedef struct { uint32_t id; const uint8_t *data; uint64_t size; } FnBinAttr;

typedef struct {
    uint32_t maxSlots, teamId, worldId, flags;
    uint64_t lobbyId;
    const FnBinAttr *memberAttrs; uint32_t memberAttrCount;
    const FnBinAttr *internalAttrs; uint32_t internalAttrCount;
    const FnBinAttr *externalAttrs; uint32_t externalAttrCount;
    bool hasSig; uint32_t sigType, sigFlag, sigMainMember;
} FnCreateRoom;

// Starts the background connection. server = "host" or "host:port".
void fn_net_start(const char *server, const char *name, const char *password, const char *titleId);
bool fn_net_ready(void);
// Registers a room on the server. Returns true with the server's room and member ids.
bool fn_net_create_room(const FnCreateRoom *in, uint64_t *roomId, uint32_t *memberId);
void fn_net_leave_room(uint64_t roomId);
