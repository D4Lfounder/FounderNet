# FounderNet

Online play for jailbroken PS4s without PSN, made by Here We Come Studio (HWC).

FounderNet lets games whose official servers are gone find matches, open lobbies, see friends and connect player to player again. It runs on our own servers and never touches Sony's network.

> **Status:** early planning. Nothing runs yet.

## How it works

| Part | What it does | Where |
|---|---|---|
| **Server** | Accounts, friends and status, lobbies and matchmaking (Matching2), connection help for peer-to-peer play (signaling and STUN), leaderboards, trophies | `server/` (built on [shadNet](https://github.com/shadps4-emu/shadNet)) |
| **Console plugin** | A GoldHEN plugin that catches a game's PSN online calls and sends them to FounderNet instead | `plugin/` |
| **Web** | Account sign-up, console link codes, who's online, open lobbies, leaderboards, game voting | `web/` |

More detail is in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## What makes it different

- **Real PS4s and PC players together.** The server speaks the same protocol as shadPS4's shadNet, so real consoles and emulator players can share lobbies.
- **Open source and self-hostable.** Anyone can run a FounderNet server.
- **Clear game status.** Every game has a page showing what works, what's being tested and what's broken ([docs/GAMES.md](docs/GAMES.md)).
- **Players vote** on which game gets added next.

## Firmware support

FounderNet runs as a GoldHEN plugin, so it works on **every firmware GoldHEN supports** (currently 5.00 to 14.02) with one build. When GoldHEN adds a firmware, FounderNet works there too. Each game is confirmed per firmware by beta testers; see [docs/GAMES.md](docs/GAMES.md).

## Rules

- For **jailbroken PS4s only**. Never sign in to real PSN on a console running FounderNet.
- Contains no Sony code, firmware or keys, and no game files. You need your own copy of each game.
- Not affiliated with Sony Interactive Entertainment.

## License

GPL-2.0-or-later, the same as shadNet, which the server is built on. See [LICENSE](LICENSE).
