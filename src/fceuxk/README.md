# FCEUXK portable core (`src/fceuxk`)

Shared by the Win32 and Qt ports. Headers document every function; this is the map.

| Header | Purpose |
| --- | --- |
| `version.h` | `FCEUXK_TITLE`, `FCEUXK_KAILLERA_APP_NAME` |
| `sha256.h` | `FK_Sha256*`, `FK_Crc32`, hex helpers |
| `romdb.h` | No-Intro lookup compiled into the exe: `FK_RomDbLookup(sha256)`, `FK_RomDbLookupCrc(crc, size)` (FDS entries without SHA-256), `FK_RomDbVersion`, `FK_RomDbRevision`. Data: `romdb.bin` from `scripts/fceuxk-romdb.ps1`; Win32 embeds it as RCDATA (`drivers/win/fk_core.rc`), CMake generates a byte array (`romdb_embed.cmake`). Both provide `FK_RomDbBlob`. |
| `romcatalog.h` | ROM folder scan with `rom-list.cache`, `FK_RomCatalogList/Find`, `FK_RomHashImage`, `FK_RomTitle`, `FK_RomReadFile` (plain or single-ROM zip), `FK_RomGetLoaded` (identity and bytes of the running game, for ROM transfer), `FK_RomCatalogAddLoaded` |
| `session.h` | Online session: `FK_SessionBegin/End`, player names, server label, nicknames (`FK_KailleraNickname` reads `n02.ini`), input exchanger, UI filter, save prevention, settings blob (`FK_SettingsCapture/Apply/Restore`), state and battery transfer |
| `chat.h` | Chat log, on-screen display, `>_` prompt API for drivers, transport sender/receiver, movie subtitles; the thread-safe numbered transcript for the Chat window (`FK_ChatLog`, `FK_ChatHistoryChangeCount`, `FK_ChatHistoryRead`; sending from the window: `FK_NetChatWindowCanSend/Send` in `netglue.h`). Chat windows: `drivers/win/fk_chatui.cpp`, `drivers/Qt/FkChatWindow.cpp`. |
| `automovie.h` | Automatic movies: `FK_AutoMovieStart/Stop/NewSegment`, per-kind toggles |
| `matterbridge.h` | Matterbridge API client (offline, native netplay host) |
| `kaillera_sync.h` | Kaillera: the `FKK3` per-frame payload protocol (5 bytes per player in every call, a warm-up for n02 v0.18's start-up window and the server's zero ticks, transfers as back-to-back calls with 5 data bytes per tick; measured client and server behaviour in the header) (`FK_KSync`, wire format in the header) over a `kailleraModifyPlayValues`/`kailleraChatSend` pair (`FK_KSyncTransport`), and the driver API bound to the session (`FK_KailleraBegin/WantsFrame/SyncStep/Poll/RequestEnd/End`, `FK_KailleraReceiveChat`, `FK_KailleraPlayerDropped`). Win32 backend: `drivers/win/fk_kaillera.cpp`; tests: `tests/fceuxk/run_kaillera_sync.{sh,ps1}`, `run_kaillera_smoke.ps1`, `run_kaillera_e2e.ps1`, `kaillera_speed_e2e.py` (real server, `kaillera_delay_proxy.py` for latency, `--log` captures the traffic for `kaillera_capture_report.py`), `kaillera_native_bench.cpp`, `realdll/run_snes9xpp_speed.ps1` (Snes9x++ transfers under the same conditions, for comparison with `realdll/run_kaillera_realdll.ps1 -MarkPort`). |
| `fsutil.h` | UTF-8 file helpers |
| `hooks.h` | Calls from the FCEUX core (not for drivers) |
| `selftest.h` | In-emulator self-test (`tests/fceuxk/run_selftest.ps1`, Linux/macOS Qt: `tests/fceuxk/run_selftest_qt.sh`) |
| `netglue.h` | Native netplay on FCEUX (all ports): `FK_NetBegin/End/StartGame/SendChat`, `FK_NetPoll` every main-loop iteration (game or not), `FK_NetEmulate` instead of `FCEUI_Emulate` while `FK_NetInGame()` (false = stalled), driver ROM loader and `received` folder, UI listener. Rollback frames run silently (`FK_HookSilentFrame`); movies record confirmed frames only. Self-test: `FCEUXK_NETTEST*` (`tests/fceuxk/run_netplay_e2e.ps1`; Linux/macOS Qt: `tests/fceuxk/run_netplay_qt_e2e.sh`; one peer per machine for Win32/Qt sessions: `run_netplay_peer.ps1`, `netplay_qt_e2e.py` with `FK_E2E_ROLE`, `compare_netplay_logs.py`; Windows host with a Linux Qt guest in WSL: `run_netplay_cross_winhost.ps1`). Win32 feature tests: late join `run_netplay_latejoin.ps1`, ZBattle II directory with `zbattle-ii.exe` `run_netplay_zbattle.ps1` (temporary CurrentUser root: `temp_trust.ps1`, certificates: `make_test_certs.ps1`), certificates and the trust prompt through the dialogs `run_netplay_certificates.ps1`, AVI during rollback `run_netplay_avi.ps1`, Run in background and config saves `run_bgrun_config_save.ps1`, Matterbridge `run_matterbridge.ps1` (`fake_matterbridge.ps1`; Qt: `run_matterbridge_qt.sh`, `fake_matterbridge.py`); shared helpers `netplay_common.ps1`. Win32 UI: `drivers/win/fk_netplay.cpp`. Qt: `drivers/Qt/FkNetplay.cpp` (emulator-thread driver in `fceuWrapperUpdate`, ROM loads on the GUI thread, options `SDL.FkNet*`) and `drivers/Qt/FkNetplayDialog.cpp` (dialogs, UI test driver `FCEUXK_NETUI_SCRIPT`; test: `tests/fceuxk/run_qt_netplay_ui_smoke.sh`). |
| `kaillera/native.h` | Native n02 Kaillera client (CMake option `FCEUXK_NATIVE_KAILLERA`, used by Qt): `FK_KNInit/SetInfos/ModifyPlayValues/ChatSend/EndGame` with kailleraclient.dll semantics (payloads up to 32 bytes, the n02 limit), `FK_KNServerLabel` for the movie, lobby API for the dialog. Qt game integration: `drivers/Qt/FkKaillera.cpp` (gameCallback, the sync loop in `fceuWrapperUpdate`, Disconnect, options `SDL.FkKaillera*`, test driver `FCEUXK_KAILLERA_AUTO`). Tests: `tests/fceuxk/run_kaillera_tests.sh`; Qt end-to-end (2-4 instances, peer-to-peer and through `kaillera_test_server.py`): `tests/fceuxk/run_kaillera_qt_e2e.sh` |
| `kaillera/directory.h` | Kaillera Reborn server list and waiting games (libcurl, optional), `kaillera-servers.conf` address book |
| `kaillera/n02/` | Open Kaillera n02 core (MIT, `LICENSE.txt`) |

## Transport checklist (Kaillera, native netplay)

1. Load the game (receive the ROM first if needed), then `FK_SessionBegin(kind, localPlayer, players, host)`.
2. Exchange names (`FK_SessionSetPlayerName`) and set `FK_SessionSetServerLabel` (Kaillera server name,
   or n02.ini `ip=`; native: host address).
3. Player 1 sends `FK_SettingsCapture`, `FK_SessionCaptureBattery`, `FK_SessionCaptureState`; others call
   `FK_SettingsApply`, `FK_SessionApplyBattery`, `FK_SessionApplyState` (all validate their input).
4. `FK_SessionSetInputExchanger` (called once per frame with the local player-1 pad), `FK_ChatSetSender`,
   incoming chat to `FK_ChatReceive`, optional `FK_SessionSetUiFilter`, `FK_SessionSetEndedCallback`.
5. `FK_AutoMovieStart()` once synchronized. `FK_SessionApplyState` closes and restarts the automatic movie itself.
6. `FK_SessionEnd()` when the game stops. Closing the game or exiting ends the session automatically and
   calls the ended callback.

Drivers persist the options (Win32: `drivers/win/fk_core.cpp`, keys `fk*` in fceux.cfg) and must wrap config
saving with `FK_SettingsBeginConfigSave/EndConfigSave` and the saved input (`FK_SessionGetSavedInput`).
