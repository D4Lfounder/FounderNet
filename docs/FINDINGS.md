# Test findings

## Portal Knights (CUSA06287 v1.01), FW 14.02, GoldHEN

### Plugin v0.1 (logger only)
- Game calls `sceNpGetState`, then `sceNpGetOnlineId` returns `0x80550006` (SIGNED_OUT), and the game shows its "system update required" message.
- Matching2 and Signaling are not loaded at game start; the game loads them later.

### Plugin v0.2 (reports signed in + PS Plus)
- Sign-in accepted: `GetOnlineId` / `GetAccountIdA` OK, and `CheckNpAvailabilityA` + `PollAsync` answered by the plugin.
- All 124 hooks installed (Matching2 and Signaling once loaded).
- Game then calls `sceNpMatching2CreateContextA` (OK, ctx 1) and `sceNpMatching2ContextStart`. Sony's real library tries Sony's servers and fails asynchronously.
- On retry, `CreateContextA` returns `0x80550C05` (CONTEXT_ALREADY_EXISTS) and the game gives up.
- Known issues: the state callback was given user id `0xffffffff` (should be the game's user id, `0x16c00926` here), and the log still lands in the game sandbox (`/mnt/sandbox/CUSA06287_000/data/FounderNet/logs/`).

### Next: Phase 3
Matching2 must be answered by FounderNet instead of Sony's library: the plugin owns the context (create/start/stop), connects to the FounderNet (shadNet) server, and returns context, room and signaling events. Reference: shadPS4 `np_matching2_*` and `np_handler` (about 10k lines of C++ using protobuf), to be ported in smaller pieces.
