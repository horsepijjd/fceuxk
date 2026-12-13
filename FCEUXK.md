# FCEUXK 0.1

FCEUXK is FCEUX 2.8.1 with netplay, Kaillera, chat and automatic movies. The emulation core is unchanged FCEUX 2.8.1; the window title reads **FCEUXK 0.1 core 2.8.1**. Windows builds use FCEUX's Win32 interface. Linux and macOS builds use the Qt interface.

The features come from two sibling projects by the same author: Snes9x++ (Kaillera, chat, Matterbridge, automatic movies, AVI recording) and VirtuaNES-K (native netplay, encryption, ZBattle II waiting games, the ROM database).

## Netplay menu

| Item | What it does |
| --- | --- |
| Network Play... | Host or join a native FCEUXK game |
| Waiting Games... | Browse or publish games on a ZBattle II directory |
| Encryption... | Encryption level and the connection report |
| Kaillera... | Open the Kaillera client |
| Disconnect | End the current native or Kaillera game |
| Send Chat | Open the chat prompt (same as the chat hotkey) |
| Chat Window... | Open the separate Chat window (transcript and input line) |
| Matterbridge... | Bridge chat to IRC, Discord and other services |
| Automatic Movies and Chat... | Recording, on-screen chat and Chat window options |

## Native netplay

Open a ROM, then choose **Netplay > Network Play...**. The host picks **Host**, a port, **Max players** (2 to 4, including the host) and **TCP** or **UDP**, then presses **Start game** once players have joined. Guests choose **Join**, enter the host's address and port, or pick a game under **Waiting games...**. Every player uses their local player 1 controls. One or two players use the standard controller ports, three or four use the Four Score. Your own input setup returns when the game ends.

- **Rollback** applies your input at once and predicts the others' input. When a prediction is wrong, the emulator rewinds and replays the frames silently. Without rollback, the game waits for everyone's input and uses the input delay.
- **Input delay** is shared by default. With three or four players the host can let each player choose their own. **Auto** uses the measured round trip. The dialog shows every player's ping.
- **Spectators** can watch if the host allows it. A spectator receives confirmed frames only and starts from the host's state. **Allow joins while playing** lets players and spectators join a running game.
- **ROM transfer** happens only when every party enables **Allow ROM transfer** and the guest has no matching ROM. Matching uses the ROM's SHA-256, so renamed files work. Received ROMs go in the `received` folder.
- **Battery saves and states.** The host supplies the battery save at the start. **Start from current state** starts everyone from the host's current state. If everyone enables **Allow state transfer**, a state the host loads during play is loaded by every player at the same frame.
- **Settings.** Settings that change emulation come from the host for the game and are restored afterwards: new or old PPU, region, overclocking, RAM initialization and seed, sprite limit and VS DIP switches. Cheats and Game Genie are off during an online game, and these settings cannot be changed until it ends. State loads through undo, the state recorder and autosave rewind are also refused.
- **Save protection.** Only player 1 writes `.sav` and FDS saves. Other players keep the host's save in memory only. While a movie plays, saves are not written either.

The Network Play window holds the session settings and the lobby (players, pings, delays, status, **Encryption...**, **Waiting games...**, **Connect**, **Start game**, **Disconnect**). Chat has its own window: the **Chat** window opens next to the game window when a session starts (lobby chat before the game, game chat during it), unless **Open the chat window automatically during netplay** is off. Closing either window keeps the session; **Disconnect** ends it.

Peers must all run FCEUXK; stock FCEUX and VirtuaNES-K are refused with a message. Windows and Qt builds play together.

### Encryption

**Encryption...** offers three levels:

| Level | What is encrypted |
| --- | --- |
| None | Nothing |
| Data | ROM, battery saves, states, chat and setup messages. Controller frames are plaintext on a second connection. |
| All | Everything |

TCP uses TLS 1.3 and UDP uses DTLS 1.3, both through wolfSSL 5.9.4. Without **Force Encryption** the host's level applies. A player who forces a level sets it for everyone, and a player forcing a different level is refused.

The host generates a self-signed certificate for each game, and guests trust it for that session. Joining from a TLS ZBattle II listing checks the host's certificate fingerprint. **Advanced...** lets you load your own PEM certificate (or full chain) and key, and set each cipher (AES-128-GCM, AES-256-GCM, ChaCha20-Poly1305) and key exchange group (P-256 + ML-KEM-768, X25519 + ML-KEM-768, P-384 + ML-KEM-1024, X25519, P-256, P-384) to Allow, Prefer or Disallow. The hybrid P-256 + ML-KEM-768 group ranks first by default. Verification uses the system certificate store and the system random number generator.

### Waiting games (ZBattle II)

Enter the directory address in **Waiting Games...**. A host checks **List my game** to publish the game; guests press **Refresh** and **Join**. The plain directory port is TCP 7846. **TLS directory** uses TCP 7847 and a certificate the system trusts. **Data** and **All** games are listed only on a TLS directory. The directory checks the advertised game port over the game's own protocol, so forward that port when hosting behind a router. A game that accepts joins while playing stays listed with its player count; other games leave the list when they start.

FCEUXK needs ZBattle II 0.2.0 or newer, which lists FCEUXK games separately from VirtuaNES-K games. FCEUXK players see only FCEUXK games, and VirtuaNES-K players do not see them.

ZBattle II's web page links each FCEUXK game as `fceuxk://host:port`, with `?transport=udp` for UDP games. On Windows, run `register-links.ps1` from the FCEUXK folder once to open these links with FCEUXK (add `-ClientExe` with the path of `fceux64.exe` or `fceux.exe` if the script is elsewhere). The handler is registered for your Windows user only. Opening a link, or starting FCEUXK with a link as its file argument, opens **Network Play** in **Join** mode with the address and transport filled in. Check your nickname and press **Connect**. On Linux, register `fceux %u` as the handler for `x-scheme-handler/fceuxk` in a `.desktop` file.

## Kaillera

Choose **Netplay > Kaillera...**. On Windows this opens `kailleraclient.dll` (Open Kaillera n02 v0.18, shipped beside the exe). Qt builds have a built-in n02 client with Servers, Peer-to-Peer, Lobby and Game Room tabs. Both report the application name **FCEUXK 0.1** and use the same protocol, so Windows and Qt players can meet in one game, on a server or peer-to-peer: the Qt client speaks the peer-to-peer protocol of the n02 v0.18 DLL, either side can host. The host needs its UDP port reachable (router port forward; on Windows allow FCEUXK in the firewall prompt).

The game list comes from your ROM folder (default: FCEUX's ROMs folder). Titles come from the built-in No-Intro database; other ROMs show the file name and CRC32. The scan is cached in `rom-list.cache`. The ROM you have open is always listed, wherever it is.

At the start of a game player 1's settings and battery save go to every player, names are exchanged for the movie, and every player powers on the console. No savestate is sent at the start. For Famicom Disk System games only the parts of player 1's disks that differ from the original disk image are sent (every player has the same ROM file), so an unmodified disk costs a few bytes and a game with a saved file costs about that file's size. Measured startup sizes of player 1's data (zlib compressed) and times at the rates measured on a 50 or 100 ms round trip:

| Player 1's battery data | Sent | +50 ms LAN | +100 ms LAN | +100 ms Bad |
| --- | --- | --- | --- | --- |
| none | 62 B | 0.2 s | 0.2 s | 0.1 s |
| 8 KB cartridge save, typical | 1 KB | 2.2 s | 2.6 s | 1.2 s |
| 8 KB cartridge save, incompressible | 8.1 KB | 18 s | 21 s | 9.5 s |
| 64 KB MMC5 save, incompressible | 64 KB | 143 s | 168 s | 76 s |
| FDS disk, unmodified (1 or 2 sides) | 93 B | 0.2 s | 0.3 s | 0.1 s |
| FDS disk with a 2 KB saved file | 2.1 KB | 4.7 s | 5.6 s | 2.5 s |

Before this change an FDS game sent every disk side: 41 KB per side for a side with 40 KB of game data (90 s per side at +50 ms), more than a savestate of the same game. A savestate holds the cartridge's battery RAM (and, for FDS, the disk changes) as well, so the startup now sends no more than a runtime savestate transfer of the same game would. The table comes from `tests/fceuxk/kaillera_sync_test.cpp` (the typical save is a model: three 768-byte slots of small values).

When player 1 loads a state, every player loads it at the same frame unless someone turned off **Allow savestate transfers**. Transfers use one small fixed 5-byte packet for the whole game and run as fast as the connection allows between frames, the method Snes9x++ uses, because Kaillera servers handle changing or large packets badly. A short warm-up at the start skips the values n02 and the server send before the game settles. On a local network a state transfers in under a second; with a 100 ms round trip a 25 KB state takes about a minute (about 30 seconds with the Bad connection type). With the same client and server FCEUXK makes as many calls per second as Snes9x++ and carries 5 bytes in each instead of 4, so its transfers are about 25% faster on a lagged connection.

Your Kaillera nickname comes from `nick=` in `n02.ini` (beside the exe or in the ROM folder), then from the netplay nickname. The movie records the server name or address from `n02.ini` (Windows) or the built-in client (Qt).

## Chat

Press **T** (a mappable hotkey) or choose **Send Chat**. The prompt `>_` appears at the bottom of the game picture with a blinking cursor. **Enter** sends and **Esc** cancels. While you type, keys go to the prompt and not to the game or hotkeys. Lines wrap at word boundaries, stack above FCEUX's own counters and messages without covering them, and fade after about ten seconds. Chat is drawn into the NES picture, so it is native size at 1x and scales with the game.

Offline, chat goes to the movie being recorded and to Matterbridge when it is enabled.

**Netplay > Chat Window...** opens a separate, resizable window that can stay open during play. It shows the whole transcript: native netplay lobby and game chat, Kaillera game chat, Matterbridge lines, offline chat and information lines (marked *), and the chat recorded in a movie while it plays back. Type in its input line and press **Enter** or **Send**; the line goes where the >_ prompt would send it (lobby chat before a native game starts). Spectators can read but not send. Keys typed in the Chat window never reach the game or the hotkeys, even with background input on. **Esc** or the close button hides the window. During native netplay the window opens by itself (without taking the keyboard from the game) when **Open the chat window automatically during netplay** is on (the default; kChatWindow in ceux.cfg, SDL.FkChatWindow on Qt).

## Automatic movies

**Automatic Movies and Chat...** has separate switches for offline play, native netplay and Kaillera, plus **Record chat**, **Show live chat on screen** and **Open the chat window automatically during netplay**. Movies are ordinary `.fm2` files in the movie folder, named after the game and the time. They start from:

- Kaillera games, and native netplay games that start from power-on: the synchronized power-on. The movie has no savestate. Cartridges with battery RAM store player 1's save as the movie's `saveram`, and the header holds player 1's RAM init option and seed, so FCEUX plays the movie from the same power-on (stock FCEUX 2.8.1 plays these movies in sync).
- FDS games: a savestate taken at the synchronized power-on, because an `.fm2` can carry disk contents only inside a savestate.
- Native netplay games started with **Start from current state**, late joiners, segments after a synchronized state load, and offline movies: a savestate.

The `.fm2` header records the region only as NTSC or PAL, and FCEUX does not apply the movie's NewPPU flag, overclocking, sprite limit or VS DIP switches on playback. Movies of Dendy games, or with those settings changed, need the same settings in the player's FCEUX (savestate-based movies have the same limit).

Online movies carry:

- `comment author` with every player's name,
- `comment kaillera server <name or address>` or `comment netplay <host address>`,
- chat as standard `subtitle <frame> <name>: <message>` lines.

Older FCEUX versions play these movies and show the chat as subtitles, and FCEUXK plays older movies unchanged. A synchronized state load closes the movie and starts a new segment.

## Matterbridge

Add an API account to a Matterbridge gateway, then enter the API URL, gateway name and optional token under **Matterbridge...**. Matterbridge works offline and when hosting native netplay; the host relays every player's chat. The token stays in memory only.

```toml
[api.fceuxk]
BindAddress = "127.0.0.1:4242"
Buffer = 100
RemoteNickFormat = "{NICK}"

[[gateway.inout]]
account = "api.fceuxk"
channel = "api"
```

## AVI recording (Windows)

**File > AVI/Wav > Advanced AVI Options...** sets the next recording:

- **OpenDML** (on by default) keeps long recordings in one AVI 2.0 file. Off, recordings split near 2 GB into `name_part2.avi` and so on.
- **ACM compression** (on by default) opens the system audio codec selector. Off records PCM.
- **Use dwStart** (on by default) compensates the measured audio codec delay with the video stream's start time. Off, the first frame is repeated instead.

## ROM database

The No-Intro dats for NES (Headered), Famicom Disk System and Famicom Network System, with aftermarket games included, are compiled into the executable as `src/fceuxk/romdb.bin`. Lookups use SHA-256 of the ROM file; FDS images are hashed without a 16-byte fwNES header. FDS entries the dat lists without a SHA-256 are matched by CRC32 and size.

Dat-o-Matic downloads sit behind a terms page and the site bans automated clients, so the build does not download dats. Download the standard dats from [Dat-o-Matic](https://datomatic.no-intro.org) with aftermarket included and the other options at their defaults, and pass their folder to the build script.

## Building

Windows, with Visual Studio 2019:

```powershell
git submodule update --init third_party/wolfssl
.\scripts\build-fceuxk.ps1 -DatDirectory C:\path\to\dats
```

The script rebuilds the ROM database, builds wolfSSL and FCEUXK for Win32 and x64, and writes `dist\fceuxk-0.1-win32.zip` and `dist\fceuxk-0.1-win64.zip`. Without `-DatDirectory` it looks in `romdb\dat` and the folder above the repository, and keeps the committed database if no dat is found.

Linux and macOS use the Qt build, as for FCEUX, with the wolfSSL submodule initialized. The CMake options `FCEUXK_BUNDLED_WOLFSSL` (default on; off uses a system wolfSSL) and `FCEUXK_NATIVE_KAILLERA` (default on) control the new parts. libcurl is optional and enables Matterbridge over HTTPS and the Kaillera server list.

Tests are under `tests/fceuxk` and `tests/fceuxk-net`. `run_selftest.ps1` runs the in-emulator self-test, and `run_netplay_e2e.ps1` and `run_kaillera_e2e.ps1` run several emulator instances against each other. The `.sh` scripts run the same checks for the Qt build.

## License

FCEUX is GPL-2.0-or-later. FCEUXK links wolfSSL, which is GPL-3.0-or-later, so FCEUXK binaries are distributed under GPL-3.0-or-later. Open Kaillera n02 is under the MIT-style license in `kaillera/OPEN-KAILLERA-LICENSE.txt`.
