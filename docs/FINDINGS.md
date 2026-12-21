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

### Plugin v0.3 (FounderNet starts the Matching2 context)
- The `sceSysmoduleLoadModule` hook works: Matching2 is hooked before `sceNpMatching2Initialize`.
- **Crash** when going online. Cause: GoldHEN's `Detour` copies a function's first instructions into a stub without fixing RIP-relative operands or relative branches. Hooked `sceNpMatching2Initialize` returned 0 but did not really initialize, so every `RegisterContextCallback` returned `0x80550C03` (NOT_INITIALIZED) and the game later crashed creating the context. In v0.2 Initialize ran before the hooks, which is why it worked there.
- Fix (v0.3.1): our own `fn_hook.c` puts the stub within 2 GB, rewrites RIP-relative operands and relative jumps, and skips any function it cannot move safely (logged as `SKIPPED`). Tested on Linux with `plugin/tests/hooktest`.

### Plugin v0.3.1 (safe hooking)
- No crash, nothing skipped. `Initialize` now works, so `RegisterContextCallback` returns 0.
- After our STARTED event the game calls `GetServerId` (we answer 1), `RegisterRoomEventCallback`, `RegisterSignalingCallback`, `SetDefaultRequestOptParam`, then `GetWorldInfoList`.
- `GetWorldInfoList` went to Sony's library and was never answered. About 3 s later the game retries from the start, gets `0x80550C05`, and shows "can't get online".

### Plugin v0.4
- FounderNet answers `GetWorldInfoList` itself: it assigns a request id and calls the game's request callback (the per-call optParam, or else the default one) with event `0x0002` and 1 world (id 1).

### Plugin v0.4 (world list)
- The world list reply worked: the game opens its online menus and lets the player go to world creation.
- On create, the game calls `sceNpGetNpReachabilityState` (answered reachable), `sceNpCheckPlus` (answered authorized), then `sceNpMatching2CreateJoinRoomA`. That went to Sony's library, was never answered, and the game showed "can't connect".

### Plugin v0.5 (hosting, local)
- `CreateJoinRoomA` is answered with a room hosted on this console: the player is owner (member 1, NAT type 2), and the internal and member attributes the game sent are kept. Event `0x7101`.
- `SetRoomDataExternal/Internal`, `SetRoomMemberDataInternal`, `SetUserInfo` and `LeaveRoom` are accepted so the host flow can continue.
- Next: send rooms to the FounderNet server so other consoles can find (`SearchRoom`) and join (`JoinRoom`) them.

### Plugin v0.5 (hosting, local)
- `CreateJoinRoomA` was answered (room created, owner) and the game moved on: `sceNpSignalingCreateContextA` OK, then `sceNpSignalingGetLocalNetInfo` (Sony's library) OK. 30 ms later the game deleted the signaling context, left the room, and showed "connection error, can't connect to server".
- Most likely cause: without PSN, Sony's library cannot learn the public (mapped) address and NAT type, so the game rejects the network info. Not confirmed yet.

### Plugin v0.5.1 (diagnostic)
- Logs the real `sceNpSignalingGetLocalNetInfo` and `sceNetCtlGetNatInfo` results, plus `sceNetCtlGetState/GetInfo/GetResult`.
- Only if the values are blank (mapped 0, NAT 0, STUN 0), fills them in (mapped = local address, NAT type 2). Both versions are logged.

### Plugin v0.5.1 results
- Confirmed: Sony's `sceNpSignalingGetLocalNetInfo` returns `local=10.0.0.3 mapped=0.0.0.0 natStatus=0` without PSN. FounderNet repaired it (mapped = local, NAT 2), but the game still gave up 30 ms later, right after `sceNetCtlGetInfo` codes 14 (IP) and 3 (MTU), which both succeeded.
- No call the game made failed, so the trigger is probably an event Sony's library sends to the game's callbacks.

### Plugin v0.5.2 (diagnostic)
- Wraps the game's signaling handler (`sceNpSignalingCreateContextA`) and its Matching2 room-event, signaling and context callbacks, and logs every event Sony sends before passing it on unchanged.

### Plugin v0.5.2 results
- No events from Sony reach the game. It quits on its own 32 ms after `GetAccountIdA`, with no failed NP calls.

### Plugin v0.5.3 (diagnostic)
- Also logs libSceNet socket calls (socket, bind, setsockopt, connect, sendto, getsockname, close) to find what the game rejects after hosting.

### Plugin v0.5.3 results
- After hosting, the game opens two P2P sockets (type 6) and binds them, all OK, then closes them 32 ms later. Sockets are not the cause.

### Plugin v0.5.4 (diagnostic)
- Logs libSceNpWebApi calls, including the API group and path of each request, to check whether the game creates a PSN session after hosting.

### Plugin v0.5.4 results: cause found
- After hosting, the game sends `POST sdk:sessionInvitation /v1/sessions` (PSN session for invites). `sceNpWebApiSendRequest2` returns `0x80552907` without PSN, and 31 ms later the game closes everything ("can't connect").

### Plugin v0.6
- FounderNet answers `sdk:sessionInvitation` web requests: HTTP 200, and for session creation `{"sessionId":"..."}`. Other web requests still go to Sony.

### Plugin v0.6 results
- Session creation answered OK (game read the sessionId). Next PSN call failed: `PUT sdk:userProfile /v1/users/<id>/presence/gameData` → 0x80552907, then the game left the room.

### Plugin v0.6.1
- FounderNet answers every web API request (no PSN): PUT/DELETE → 204, others → 200 `{}`, session create → 200 with sessionId.

### Plugin v0.6.1 results: HOSTING WORKS
- Portal Knights loads into the hosted world. Session create answered (200 + sessionId), presence PUT answered (204), later commerce/entitlement GETs answered (200 {}). The in-game invite button works.
- Rooms and the session still exist only on the host console. Next: register rooms with the FounderNet server so a second console can find and join them.

### Plugin v0.7: first server connection
- New `fn_net.c`: shadNet protocol client (TCP 31313). Logs in (creates the account on first run; a random password is saved to config.ini), ContextStart, STUN ping on UDP 31314 so the server records the outside address.
- Hosting registers the room on the server (CreateRoom) and uses the server's room id; leaving sends LeaveRoom. Without a server, hosting still works locally.
- config.ini gains `server=` (the FounderNet server address; kept out of this repo) and `password=`.

### Plugin v0.7 results
- Connected to the server on the LAN, account created, signed in, STUN reply received (outside address seen as 10.0.0.3 on the LAN).
- ~15 s later the server sent notification 19 (ClientRejected) and closed: clientversions.cfg has `deny empty` and the plugin sent no version.

### Plugin v0.7.1
- Sends SetClientVersion (`FounderNet-0.7.1`) after login; logs the server's sign-out message; reconnects after a lost connection.

### Plugin v0.7.1 results: SERVER HOSTING WORKS
- Signed in to the FounderNet server (new account), version check passed, STUN reply received.
- Hosting registered room 0x1 on the server (member 17); leaving the world sent LeaveRoom (ok). Session create/leave answered.
- Note: a fixed password in config.ini avoids the earlier mismatch when the saved password was lost.
