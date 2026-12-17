# Plugin hook list

These are the PS4 system functions the FounderNet GoldHEN plugin has to take over, so a game thinks it's on PSN when it's actually talking to FounderNet. The list comes from the functions shadPS4 implements for its shadNet support, which we use as the reference for what each call has to do (shadPS4 is also GPL-2.0).

## Priority 1: what a peer-to-peer game needs to get online

### `libSceNpManager`: "am I signed in?" (49 functions in shadPS4)
Without these, games refuse to go online at all. A jailbroken console with no PSN sign-in fails these checks.
- State and sign-in: `sceNpGetState`, `sceNpRegisterStateCallback(A)`, `sceNpCheckCallback`, `sceNpHasSignedUp`
- Availability: `sceNpCheckNpAvailability(A)`, `sceNpCheckNpReachability`, `sceNpGetNpReachabilityState`
- Identity: `sceNpGetOnlineId`, `sceNpGetNpId`, `sceNpGetAccountId(A)`, `sceNpGetUserIdByOnlineId`, plus the country, language and date-of-birth getters
- **PS Plus checks:** `sceNpCheckPlus`, `sceNpIsPlusMember`, `sceNpNotifyPlusFeature`. These always answer "yes", so nobody needs PS Plus.
- Requests: `sceNpCreateRequest`, `sceNpCreateAsyncRequest`, `sceNpPollAsync`, `sceNpWaitAsync`, `sceNpAbortRequest`, `sceNpDeleteRequest`

### `libSceNpMatching2`: lobbies and rooms (58 functions)
- Setup: `Initialize`, `Terminate`, `CreateContext(A)`, `ContextStart`, `ContextStop`, `DestroyContext`, `GetServerId`, `GetWorldInfoList`
- Callbacks (how the server pushes events back to the game): `RegisterContextCallback`, `RegisterRoomEventCallback`, `RegisterRoomMessageCallback`, `RegisterLobbyEventCallback`, `RegisterSignalingCallback`
- Rooms: `CreateJoinRoom(A)`, `SearchRoom`, `JoinRoom(A)`, `LeaveRoom`, `KickoutRoomMember`, `GrantRoomOwner`, and the room and member data get/set calls
- Lobbies: `JoinLobby`, `LeaveLobby`, `GetLobbyInfoList`, lobby member data
- Messages: `SendRoomMessage`, `SendRoomChatMessage`, `SendLobbyChatMessage`
- Signaling helpers: `SignalingGetConnectionStatus`, `SignalingGetConnectionInfo(A)`, `SignalingGetPingInfo`, and the peer and local net-info calls
- All `sceNpMatching2…` calls map to shadNet's matching commands (`cmd_matching.cpp`, and `matching.md` in the shadNet docs).

### `libSceNpSignaling`: connecting two consoles (22 functions)
- `Initialize`, `Terminate`, `CreateContext(A)`, `DeleteContext`, `ActivateConnection(A)`, `DeactivateConnection`, `TerminateConnection`, `GetConnectionStatus`, `GetConnectionInfo(A)`, `GetConnectionFromNpId`, `GetLocalNetInfo`, and the peer net-info calls
- This uses shadNet's UDP 31314 service (see `signaling.md`) to learn each player's real public address.

## Good news for real hardware
Game traffic goes over the PS4's **P2P sockets** (`SOCK_DGRAM_P2P`). shadPS4 has to emulate those, but on a real PS4 the system already handles them. So the plugin doesn't have to carry game traffic. It only has to give the game the right peer addresses through Matching2 and Signaling, and the console does the rest.

## Priority 2: later
- `libSceNpScore` (51 functions): leaderboards
- `libSceNpTus` (135 functions): per-player cloud data some games need online
- `libSceNpTrophy`: trophy syncing to FounderNet profiles
- `libSceNpWebApi` / `NpWebApi2`: friends, presence and invitations in newer games

## Plan for the first build (Phase 1)
A GoldHEN plugin that hooks everything in Priority 1 but **only logs** each call (name, arguments, return value) and then passes it to the real function. Running one game with it shows exactly which calls that game uses and in what order. That keeps us from guessing.
