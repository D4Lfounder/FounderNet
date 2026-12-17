# Console plugin

## FounderNet plugin (`np_logger` folder)

**v0.2:** the console reports that it is **signed in** as your FounderNet name with PS Plus, and the plugin waits for libraries the game loads later (matchmaking). Matchmaking calls are still only logged.

Your name goes in `/data/FounderNet/config.ini` (`name=YourName`, 3-16 characters). The file is created on first run.

### v0.1: research logger
A GoldHEN plugin that hooks 124 PSN (NP) system functions (sign-in, Matching2, Signaling) and logs every call to a file. It passes every call through **unchanged**, so the game behaves exactly as it would without the plugin. It only records.

### Install (any GoldHEN firmware)
1. Make sure **Plugins** are enabled in GoldHEN's settings.
2. With GoldHEN's FTP server on, copy `foundernet_np_logger.prx` to `/data/GoldHEN/plugins/`.
3. Edit `/data/GoldHEN/plugins.ini` and add the game it should run on:
   ```ini
   [CUSA06287]
   /data/GoldHEN/plugins/foundernet_np_logger.prx
   ```
4. Start the game and try to go online (host or join a game, open the online menu). Then close the game.
5. Copy the log off the PS4 over FTP: `/data/FounderNet/logs/CUSA06287.log`

To remove it, delete those two lines from `plugins.ini`.

### Build
Needs the OpenOrbis PS4 Toolchain (v0.5.2) and the GoldHEN Plugins SDK:
```bash
export OO_PS4_TOOLCHAIN=/path/to/PS4Toolchain GOLDHEN_SDK=/path/to/GoldHEN_Plugins_SDK
make -C $GOLDHEN_SDK
python3 tools/gen_hooks.py np_logger/source/hooks_gen.h
mkdir -p out/prx_final out/elf_final && make -C np_logger
```
The output is `out/prx_final/foundernet_np_logger.prx`.

`common/` comes from the GoldHEN Plugins Repository (GPL-3.0), so the built plugin is distributed under **GPL-3.0**. That is allowed because FounderNet is GPL-2.0-or-later. The GoldHEN SDK is MIT.
