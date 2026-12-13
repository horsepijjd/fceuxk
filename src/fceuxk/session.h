// FCEUXK - the shared online-session model used by Kaillera and native netplay on every port.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
//
// Transports (Kaillera DLL, native n02, native netplay) call FK_SessionBegin when a game starts
// and FK_SessionEnd when it stops. The core then applies the policies from DESIGN.md:
//  * input: 1-2 players use the standard ports, 3-4 the Four Score; the offline input
//    configuration is restored at the end. Every player uses their local player-1 controls.
//  * saves: players other than player 1 (and anyone while a movie plays) never write .sav or
//    FDS saves while someone else's save is loaded; see FK_SaveBlocked.
//  * settings: emulation settings come from player 1 (FK_SettingsCapture/Apply) and are restored
//    afterwards; changing them during a session is blocked. Cheats and Game Genie are off.
//  * UI: loading states, movies, TAS Editor, reset/power/disk/coin commands are blocked unless a
//    transport installs a UI filter (FK_SessionSetUiFilter).
// All functions run on the emulation thread unless noted.

#ifndef FCEUXK_SESSION_H
#define FCEUXK_SESSION_H

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

enum FK_SessionKind
{
	FK_SESSION_NONE = 0,
	FK_SESSION_NATIVE = 1,     // FCEUXK native netplay
	FK_SESSION_KAILLERA = 2    // Kaillera (DLL on Win32, native n02 client on Qt)
};

#define FK_MAX_PLAYERS 4
#define FK_NAME_MAX 63          // bytes of UTF-8 in a player name

// ---- lifecycle -------------------------------------------------------------------------------
// localPlayer: 1-4, or 0 for a spectator. playerCount: 1-4. Requires a loaded game.
// Saves the offline input configuration, cheat/Game Genie state, stops an offline automatic movie,
// and configures the ports for playerCount. Returns false (and changes nothing) on bad arguments.
bool FK_SessionBegin(FK_SessionKind kind, int localPlayer, int playerCount, bool host);
// Restores input, settings (if FK_SettingsApply was used), cheats and Game Genie; stops the
// session's automatic movie; clears names and the server label. Safe to call when inactive.
void FK_SessionEnd(void);

bool FK_SessionActive(void);
FK_SessionKind FK_SessionGetKind(void);
int FK_SessionLocalPlayer(void);      // 0 = spectator
int FK_SessionPlayerCount(void);
bool FK_SessionIsHost(void);
// Reconfigures ports when the player count changes mid-session (1-4).
bool FK_SessionSetPlayerCount(int playerCount);
// The core ends the session itself when the game is closed or the emulator exits; it then calls
// this so the transport can disconnect. Load a transferred ROM before FK_SessionBegin.
typedef void (*FK_SessionEndedFn)(void *user);
void FK_SessionSetEndedCallback(FK_SessionEndedFn fn, void *user);
// ---- names and labels -------------------------------------------------------------------------
// Player names (1-4) exchanged by the transport; used for chat and movie authors.
// Names are cleaned (control characters removed) and cut to FK_NAME_MAX bytes.
void FK_SessionSetPlayerName(int player, const char *name);
std::string FK_SessionGetPlayerName(int player);     // "" if unknown
// "Name1, Name2, ..." for players 1..playerCount ("Player N" for unknown names).
std::string FK_SessionAuthors(void);
// Server name or address for the movie header: Kaillera passes the server name (or n02.ini ip=
// when the DLL does not report one), native netplay the host address. The automatic movie writes
// "comment kaillera server <label>" or "comment netplay <label>".
void FK_SessionSetServerLabel(const char *label);
std::string FK_SessionGetServerLabel(void);

// Local nickname for native netplay (persisted by the netplay UI) and as Kaillera fallback.
void FK_SetNetplayNickname(const char *name);
std::string FK_GetNetplayNickname(void);
// Reads "key=" from an n02.ini in dir ("" if absent). Thread-safe.
std::string FK_ReadN02Value(const std::string &dir, const char *key);
// The same, only inside [section] (n02 keeps the server and peer-to-peer settings apart).
std::string FK_ReadN02SectionValue(const std::string &dir, const char *section, const char *key);
// Kaillera nickname: nick= from n02.ini beside the exe, then the ROM folder, else the netplay nickname.
std::string FK_KailleraNickname(const std::string &exeDir, const std::string &romDir);

// ---- input exchange --------------------------------------------------------------------------
// Called once per emulated frame from FCEU_UpdateInput, after local input is read and before the
// frame is recorded to a movie. localPad is the local player-1 pad; the callback writes the pads
// of all players into joy[0..3] (it may block until remote input arrives). Not called while a
// movie plays back. Pass NULL to remove.
typedef void (*FK_InputExchanger)(uint8_t localPad, uint8_t joy[4], void *user);
void FK_SessionSetInputExchanger(FK_InputExchanger fn, void *user);
void FK_SessionExchangeInput(uint8_t joy[4]);   // core hook (input.cpp)

// ---- UI policy -------------------------------------------------------------------------------
// Return true to allow a FCEUI_* action (EFCEUI from driver.h) during the session.
typedef bool (*FK_SessionUiFilter)(int ui, void *user);
void FK_SessionSetUiFilter(FK_SessionUiFilter fn, void *user);
bool FK_SessionAllowsUI(int ui);                // core hook (FCEU_IsValidUI)
// The policy used when no filter is installed (filters call it for actions they do not handle).
bool FK_SessionDefaultAllowsUI(int ui);
bool FK_SessionUiIsStateLoad(int ui);           // FCEUI_LOADSTATE or FCEUI_QUICKLOAD

// ---- user state loads (FCEUI_LoadState) -------------------------------------------------------
// When the UI filter allowed a user's state load, FCEUI_LoadState calls before() first (return
// false to cancel) and after(ok) once the load finished or failed. Removed by FK_SessionEnd.
typedef bool (*FK_StateLoadBeforeFn)(void *user);
typedef void (*FK_StateLoadAfterFn)(bool ok, void *user);
void FK_SessionSetStateLoadHooks(FK_StateLoadBeforeFn before, FK_StateLoadAfterFn after, void *user);
bool FK_SessionBeforeUserStateLoad(void);       // core hook (state.cpp)
void FK_SessionAfterUserStateLoad(bool ok);     // core hook (state.cpp)

// Power-cycles the console for a synchronized start: every peer calls it after FK_SettingsApply
// (player 1's RAM init seed is kept) and before FK_SessionApplyBattery. Requires a session.
// It powers on the way FCEUX's movie playback does (save RAM cleared, then the local battery
// written back), so FK_AutoMovieStartAtPowerOn can record a movie that starts from here.
bool FK_SessionPowerCycle(void);

// ---- save prevention -------------------------------------------------------------------------
// True while battery (.sav) and FDS disk saves must not be written: during a session as a
// player other than 1, after someone else's save or state was loaded (until the game closes),
// or while a movie plays or was played on this game.
bool FK_SaveBlocked(void);
const char *FK_SaveBlockedReason(void);
// Marks the loaded battery data as someone else's until the game is closed.
void FK_SaveMarkForeign(void);
// ---- settings that affect emulation ----------------------------------------------------------
// Blob layout (version 1, 16 bytes): "FKS" 0x01, flags (bit0 new PPU, bit1 overclock,
// bit2 skip 7-bit overclocking, bit3 sprite limit disabled), region (0 NTSC, 1 PAL, 2 Dendy),
// RAM init option (0-3), VS DIP switches, uint16 LE post-render scanlines (0-999), uint16 LE
// vblank scanlines (0-999), uint32 LE RAM init seed.
#define FK_SETTINGS_BLOB_SIZE 16
// Current local settings (what player 1 sends).
bool FK_SettingsCapture(std::vector<uint8_t> &out);
// Validates and applies player 1's settings. The local settings are saved the first time and
// restored by FK_SettingsRestore / FK_SessionEnd. Returns false (nothing changed) if invalid.
bool FK_SettingsApply(const uint8_t *data, size_t size);
void FK_SettingsRestore(void);
// True while a session is active: UI paths must not change the settings above, cheats or Game Genie.
bool FK_SettingsLocked(void);
// Setter guard for core functions: false (and shows a message) when the change must be refused.
bool FK_SettingsChangeAllowed(void);
// Win32/Qt config saving: temporarily puts the user's own values back into the globals so the
// config file never stores session values. Always call in pairs.
void FK_SettingsBeginConfigSave(void);
void FK_SettingsEndConfigSave(void);
// Offline input configuration saved at FK_SessionBegin (for config saving). False if none.
struct FK_SavedInput
{
	bool fourscore, microphone;
	int port0, port1, portFC;   // ESI / ESIFC values
};
bool FK_SessionGetSavedInput(FK_SavedInput *out);

// ---- state and battery transfer ----------------------------------------------------------------
#define FK_STATE_SIZE_LIMIT (4u * 1024u * 1024u)
#define FK_BATTERY_SIZE_LIMIT (1u * 1024u * 1024u)
// Compressed FCEUX savestate of the running game without movie data (any movie is ignored).
// level: zlib level 1 (fast, the default) to 9 (smallest; Kaillera transfers use it).
bool FK_SessionCaptureState(std::vector<uint8_t> &out, int level = 1);
// Validates (sizes, chunk layout) and loads a state from FK_SessionCaptureState. The load is not a
// movie rerecord and skips movie checks; a recording automatic movie is closed and a new segment
// starts after the load; a manual movie is stopped (and saved) first. Marks the save foreign
// unless the local player is 1.
bool FK_SessionApplyState(const uint8_t *data, size_t size);
// Battery RAM (cartridge) or FDS disk sides of the running game: "FKB1", type (1 cart, 2 FDS),
// block count, then per block uint32 LE length + data. Empty data and true if the game has none.
// Native netplay and the test traces use this full form.
bool FK_SessionCaptureBattery(std::vector<uint8_t> &out);
// The same for Kaillera, where every byte costs a tick: FDS games send type 3, the changes
// against the original disk image every peer loaded (FK_FdsDeltaEncode in kaillera_sync.h;
// a few bytes when player 1's disks are unmodified). Falls back to type 2 when the original
// image is not in memory. Carts: the same as FK_SessionCaptureBattery.
bool FK_SessionCaptureBatteryCompact(std::vector<uint8_t> &out);
// Applies player 1's battery data in memory only (never written to disk on this machine).
// Accepts types 1, 2 and 3 (type 3 is rebuilt on this machine's original disk image, whose
// CRC-32 must match player 1's).
bool FK_SessionApplyBattery(const uint8_t *data, size_t size);

#endif
