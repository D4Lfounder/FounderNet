# Architecture

```
 PS4 (GoldHEN)                          FounderNet server
 ┌────────────────────────┐   TCP/TLS   ┌───────────────────────────┐
 │ Game                   │ ──────────▶ │ accounts / friends        │
 │  └ calls sceNp* APIs   │             │ Matching2 rooms & lobbies │
 │ FounderNet plugin      │ ◀────────── │ signaling + STUN          │
 │  └ hooks those calls,  │             │ scores / TUS / trophies   │
 │    speaks shadNet      │             └───────────────────────────┘
 └──────────┬─────────────┘                        ▲
            │ game traffic goes console to console │ same protocol
            ▼                                      │
        other PS4s  ◀──────────────────────▶  shadPS4 players (PC)
```

## Server
Starts as shadNet (C++17, Qt6, protobuf, SQLite). Its own docs cover `protocol.md`, `matching.md`, `signaling.md` and `database.md`. We keep wire compatibility with upstream so shadPS4 players can join our lobbies.

## Console plugin
A GoldHEN plugin that loads into the game process and hooks these PSN libraries:

- `libSceNpManager`: sign-in state and online ID
- `libSceNpMatching2`: contexts, worlds, lobbies, rooms, search and join
- `libSceNpSignaling`: setting up peer-to-peer connections
- `libSceNpScore`, `libSceNpTus`, `libSceNpTrophy` (later)

shadPS4's own versions of these libraries are the reference for what each call must return. The first build will only log calls so we can see what a real game does.

## Web
Sign-up and sign-in, console link codes, a status dashboard, leaderboards and game voting.
