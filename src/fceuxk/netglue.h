// FCEUXK - native netplay glue: connects the netplay library (net/net.h, net/rollback.h) to FCEUX.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Ported from VirtuaNES-K's KNet integration by the same author.
//
// Shared by every port. The driver
//  * calls FK_NetPoll() once per main-loop iteration on the emulation thread, with or without a
//    game loaded (lobby events, the game start, ROM loading, chat),
//  * runs a frame with FK_NetEmulate() instead of FCEUI_Emulate() while FK_NetInGame() is true,
//    and treats a false return as a stall: present nothing new, keep the UI responsive, call again,
//  * supplies a ROM loader (FK_NetSetRomLoader) and the folder for transferred ROMs,
//  * shows events through a listener (FK_NetSetListener) and calls the lobby functions below.
// Everything here runs on the emulation thread (Qt: hold the emulator mutex when calling from the
// GUI thread; the listener then runs on the emulation thread). The Session methods returned by
// FK_NetSession() are thread-safe.
//
// While a game runs, the frame controller emulates frames through FCEUI_Emulate. Rollback
// re-simulation runs silently (FK_NetSilentFrame: no picture, sound, AVI/WAV data, HUD, tools,
// Lua callbacks); only the presented frame reaches the driver. Rollback states are uncompressed
// in-memory savestates taken with the movie hidden (no rerecords, no movie checks). Movies record
// only confirmed frames (FCEUMOV_AppendExternalRecord), chat lines go into the movie at their
// confirmed frame on every peer, and a host state load starts a new automatic movie segment.

#ifndef FCEUXK_NETGLUE_H
#define FCEUXK_NETGLUE_H

#include "net/net.h"

#include <stdint.h>
#include <string>

struct FK_NetOptions
{
	bool host;
	std::string nick;               // UTF-8; empty: FK_GetNetplayNickname(), else "Player"
	fceuxk::net::Transport transport;
	int port;                       // host: listen port; guest: default port for the address
	int inputDelay;                 // -1 Auto, 0..20 frames
	bool allowRomTransfer;
	bool allowStateTransfer;
	fceuxk::net::EncryptionSettings encryption;

	// Host.
	int maxPlayers;                 // 2..4
	bool sameDelay;                 // false: with 3-4 players everyone picks their own delay
	bool allowSpectators;
	bool allowLateJoin;
	bool startFromState;            // start from the host's current state (needs state transfer)
	bool rollback;
	int rollbackFrames;
	bool listGame;                  // post the game to the ZBattle II directory
	std::string directory;          // "host" or "host:port"
	bool directoryTls;

	// Guest.
	std::string address;            // "host" or "host:port"
	bool spectate;
	std::string expectedFingerprint; // from a TLS waiting-games listing

	// Tests.
	bool loopbackOnly;
	std::string directoryTrustPem;

	FK_NetOptions();
};

enum FK_NetEventKind
{
	FK_NET_EVENT_LOBBY = 0,     // FK_NetLobby() changed
	FK_NET_EVENT_CHAT,          // text: "<nick>: <message>" (lobby and game)
	FK_NET_EVENT_TRUST,         // text: fingerprint; answer with FK_NetSession()->ConfirmFingerprint
	FK_NET_EVENT_STATUS,        // text: information for the status line or chat log
	FK_NET_EVENT_STARTED,       // the game started on this peer
	FK_NET_EVENT_ENDED          // text: reason; the session is gone
};
typedef void (*FK_NetListener)(FK_NetEventKind kind, const std::string &text, void *user);
void FK_NetSetListener(FK_NetListener fn, void *user);

// Loads a ROM file (UTF-8 path, may be a single-ROM .zip) as the current game. True on success.
typedef bool (*FK_NetRomLoader)(const std::string &path, void *user);
void FK_NetSetRomLoader(FK_NetRomLoader fn, void *user);
// Folder for transferred ROMs (UTF-8), normally "received" beside the configuration file.
void FK_NetSetReceivedFolder(const std::string &folder);
std::string FK_NetGetReceivedFolder(void);

// Starts hosting or joining. Hosting needs a loaded game. False with error on failure.
bool FK_NetBegin(const FK_NetOptions &options, std::string &error);
// Leaves the session (a host ends it for everyone) and restores the offline setup. Safe when idle.
void FK_NetEnd(const char *reason);
bool FK_NetActive(void);            // lobby, starting or running
bool FK_NetInGame(void);            // starting or running: drive frames with FK_NetEmulate
bool FK_NetIsHost(void);
// NULL when idle. For SetInputDelay, SetSeparateDelay, ConfirmFingerprint and status queries.
fceuxk::net::Session *FK_NetSession(void);
fceuxk::net::LobbyInfo FK_NetLobby(void);
// Host: start the game with the players in the lobby. False with error if it cannot start now.
bool FK_NetStartGame(std::string &error);
// Chat from the netplay window: lobby chat before the game, FK_ChatSubmit during it.
void FK_NetSendChat(const std::string &text);
// Chat window (drivers): true if a line typed there can be sent now. Native netplay: players in the
// lobby or game (not spectators). Otherwise as FK_ChatAvailable (Kaillera game, movie recording,
// offline Matterbridge).
bool FK_NetChatWindowCanSend(void);
// Sends a line typed in the Chat window: FK_NetSendChat during native netplay, else FK_ChatSubmit.
// False if it could not be sent.
bool FK_NetChatWindowSend(const std::string &text);
// One line describing the current state ("Waiting for players...", "Running as P2", ...).
std::string FK_NetStatusText(void);

struct FK_NetStats
{
	uint32_t frame;          // next frame to run
	uint32_t confirmed;      // frames below this are confirmed
	unsigned rollbacks, resimulated, stalls;
	bool rollback;
};
FK_NetStats FK_NetGetStats(void);

// Driver main loop.
void FK_NetPoll(void);
// Runs one frame period. True: a frame was presented (outputs as FCEUI_Emulate). False: stalled.
bool FK_NetEmulate(uint8_t **gfx, int32_t **sound, int32_t *soundSize, int skip);
// True while FCEUI_Emulate runs a silent rollback frame (core hook).
bool FK_NetSilentFrame(void);

// Automated tests: FCEUXK_NETTEST=<log file> (and FCEUXK_NETTEST_* variables, see netglue.cpp)
// hosts or joins on startup, runs a number of frames and logs a RAM hash per confirmed frame.
// Called by the drivers after the configuration is loaded.
void FK_NetTestRequestFromEnvironment(void);

#endif
