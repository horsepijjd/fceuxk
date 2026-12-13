// FCEUXK native Kaillera client: the Open Kaillera n02 core (kaillera/n02, MIT) behind an API
// equivalent to kailleraclient.dll, plus the lobby functions the Qt dialog needs.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from Snes9x++ kaillera/native.cpp (same author). The per-frame synchronization of
// names, settings, saves and states is not here: the shared Kaillera sync layer runs on top of
// FK_KNModifyPlayValues exactly as it does on top of the DLL's kailleraModifyPlayValues.
//
// Threading
//  * FK_KNInit starts a network thread that polls the n02 core while no game runs (lobby, room,
//    peer-to-peer handshake). Every function here is thread-safe.
//  * gameCallback runs on that network thread (as the DLL calls it from its own thread). The
//    emulator then loads the game and calls FK_KNModifyPlayValues once per frame from the
//    emulation thread; the network thread stops polling until the game ends.
//  * chatReceivedCallback and clientDroppedCallback run inside FK_KNModifyPlayValues (emulation
//    thread) during a game, so chat lands on a well-defined frame.
//  * Callbacks are never called with internal locks held; they may call any FK_KN function.

#ifndef FCEUXK_KAILLERA_NATIVE_H
#define FCEUXK_KAILLERA_NATIVE_H

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

// ---- kailleraclient.dll equivalent ------------------------------------------------------------
// Same members and meaning as kailleraInfos (kailleraclient.h, API 0.84), without WINAPI.
struct FK_KailleraInfos
{
	const char *appName;     // FCEUXK_KAILLERA_APP_NAME; max 127 bytes
	const char *gameList;    // names separated by '\0', ending with "\0\0"
	int (*gameCallback)(char *game, int player, int numplayers);        // player 1-8 (0 never: no spectators)
	void (*chatReceivedCallback)(char *nick, char *text);              // in-game chat, own lines included
	void (*clientDroppedCallback)(char *nick, int playernb);
	void (*moreInfosCallback)(char *gamename);                         // optional, may be NULL
};

int FK_KNGetVersion(char version[16]);   // "n02 v0.5r1"
int FK_KNInit(void);                     // starts the network thread; 0 on success
int FK_KNShutdown(void);                 // disconnects, stops the thread
// Copies the strings. May be called again (e.g. after a ROM folder rescan) to replace the list.
int FK_KNSetInfos(const FK_KailleraInfos *infos);
// One call per frame with this player's values (size bytes, 1-64). values must have room for
// 8 * size bytes. Returns the number of bytes received (all players' values concatenated, player
// 1 first), 0 during the first frames of input delay, or -1 when the game ended or the
// connection was lost. Blocks until the other players' input of the frame arrives.
int FK_KNModifyPlayValues(void *values, int size);
int FK_KNChatSend(const char *text);     // in-game chat (max 240 bytes are sent)
int FK_KNEndGame(void);                  // the local player stops the game

// ---- server identity for the movie header -----------------------------------------------------
std::string FK_KNServerName(void);       // server name from the listing or favorite, may be ""
std::string FK_KNServerAddress(void);    // "host:port", or "p2p host:port" / "p2p UDP port N"
// "Name (host:port)" or the address: what FK_SessionSetServerLabel should receive.
std::string FK_KNServerLabel(void);

// ---- lobby (Qt dialog) ------------------------------------------------------------------------
struct FK_KNRoom
{
	unsigned int id;
	std::string name, emulator, owner, players;
	int status;              // 0 waiting, 1 playing, 2 not joinable
};

struct FK_KNUser
{
	unsigned short id;
	std::string name;
	int ping, speed, status; // speed 1-6 (LAN .. Bad); lobby status 0 playing, 1 idle, 2 in a game
};

struct FK_KNView
{
	bool connected, loggedIn, peer, inRoom, hosting, playing, ready;
	std::string address, roomName, notice;
	int frameDelay;          // -1 unless playing on a server
	FK_KNView() : connected(false), loggedIn(false), peer(false), inRoom(false), hosting(false),
		playing(false), ready(false), frameDelay(-1) {}
};

// Directory entry (Kaillera Reborn master list or waiting games) or a favorite.
struct FK_KNListing
{
	std::string name, host;
	int port;
	std::string emulator, owner, location, users, games, version, server;
	int ping;
	FK_KNListing() : port(0), ping(-1) {}
};

FK_KNView FK_KNGetView(void);
std::vector<FK_KNRoom> FK_KNRooms(void);
std::vector<FK_KNUser> FK_KNUsers(bool room);
std::vector<std::string> FK_KNLobbyChat(void);
std::vector<std::string> FK_KNRoomChat(void);
std::vector<std::string> FK_KNGameList(void);     // from FK_KNSetInfos
bool FK_KNHasGame(const std::string &name);

// Server connection. speed: 1 LAN .. 6 Bad. serverName is only used for the movie label.
bool FK_KNConnect(const std::string &host, int port, const std::string &nick, int speed,
	const std::string &serverName = std::string());
// Connects to a listing; for a waiting game, joins its room once logged in (the game must be in
// the game list and the emulator must be FCEUXK's appName).
bool FK_KNConnectToListing(const FK_KNListing &entry, const std::string &nick, int speed);
// Peer-to-peer over UDP: host = "" hosts on port with game (from the game list); otherwise joins
// host:port and the host's game must be in the local game list. Both select Ready to start.
bool FK_KNOpenPeer(const std::string &host, int port, const std::string &nick, const std::string &game);
void FK_KNDisconnect(void);

void FK_KNSendChat(const std::string &text, bool room);   // lobby or room chat
bool FK_KNCreateRoom(const std::string &game);
bool FK_KNJoinRoom(unsigned int id);
void FK_KNStartGame(void);       // server: owner starts; peer-to-peer: toggles Ready
void FK_KNLeaveRoom(void);       // peer-to-peer: disconnects
void FK_KNKick(unsigned short id);
// Round trip in ms to a Kaillera server ("PING"/"PONG" on its UDP port), -1 if no reply.
// Refused while a game runs.
int FK_KNPing(const std::string &host, int port, int limitMs = 450);

#endif
