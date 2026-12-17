# Roadmap

## Phase 0: Research
- [x] List every sceNp* function the plugin must hook ([HOOKS.md](HOOKS.md))
- [ ] Choose the first test game (peer-to-peer, official servers shut down)
- [x] Firmware: one GoldHEN plugin build for every GoldHEN-supported firmware (5.00 to 14.02)
- [ ] Beta testers on several firmwares (FounderNet Discord)

## Phase 1: Logging plugin
- [x] GoldHEN plugin that logs every NP call (`plugin/np_logger`)
- [x] First log from Portal Knights (CUSA06287 v1.01) on FW 14.02: game stops at `sceNpGetOnlineId` = SIGNED_OUT
- [x] v0.2: report signed in + PS Plus, hook matchmaking when it loads (see [FINDINGS.md](FINDINGS.md))
- [ ] v0.3: FounderNet starts/stops the Matching2 context and sends STARTED (0x6F02); hooks on sceSysmoduleLoadModule; fixed user id (testing)

## Phase 2: Server up
- [ ] Build shadNet and host it as the FounderNet server
- [ ] Account sign-up

## Phase 3: First game online
- [ ] Sign-in plus Matching2 hooks for game #1
- [ ] Signaling and peer-to-peer working between two real PS4s
- [ ] Cross-play test: PS4 and shadPS4 in the same lobby

## Phase 4: Make it better
- [ ] Web dashboard: who's online, lobbies, leaderboards
- [ ] Console link codes
- [ ] Game status pages and voting
- [ ] More games
