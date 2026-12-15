# FCEUXK release notes

## 0.1 (core FCEUX 2.8.1)

First release. See `README.md` for how to use each feature.

- Native netplay for 2 to 4 players over TCP or UDP, with rollback or delay-based play, spectators, joining a running game, per-player ping and delay, ROM transfer when every party allows it, battery save and state transfer from the host, and synchronized emulation settings. The Windows Network Play dialog replaces the old fceu-server client; Qt builds get the same dialogs in place of the stock Qt NetPlay menu.
- Netplay encryption (None, Data, All) with TLS 1.3 and DTLS 1.3 from wolfSSL 5.9.4, per-game self-signed certificates, custom certificates, and cipher and key exchange group policies including hybrid ML-KEM groups.
- ZBattle II waiting-game listing and browsing, plain or over TLS, with ZBattle II 0.2.0 or newer. FCEUXK games are listed separately from VirtuaNES-K games. `fceuxk://` links from the ZBattle II web page open Network Play with the address filled in; `register-links.ps1` registers the handler on Windows.
- Kaillera through `kailleraclient.dll` on Windows and a built-in n02 client in Qt builds, application name "FCEUXK 0.1", with the No-Intro ROM database for game names, nickname exchange from `n02.ini`, player 1's settings and battery save at the start (for FDS games only the disk changes), a synchronized power-on instead of a startup savestate, and savestate transfer during play.
- Automatic `.fm2` movies for offline play, native netplay and Kaillera, with player names, the Kaillera server or netplay host, and chat stored as standard subtitles. Online games that start from power-on record from that power-on (player 1's battery as `saveram`), so stock FCEUX plays them too.
- A separate Chat window (Netplay > Chat Window) for lobby, in-game, Matterbridge and recorded chat, apart from the Network Play settings window.
- On-screen chat with a ZSNES-style `>_` prompt, offline chat for movies and Matterbridge, and Matterbridge bridging offline and when hosting native netplay.
- Saves are not written while someone else's save is loaded (online as a player other than player 1, or while a movie plays).
- Windows AVI recording with OpenDML, ACM audio compression and codec delay compensation (dwStart or repeated frames), set under Advanced AVI Options.
- The No-Intro NES, FDS and Famicom Network System dats (aftermarket included) compiled into the executable.
