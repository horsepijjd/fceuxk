// FCEUXK native Kaillera client (n02 core) with a kailleraclient.dll-equivalent API.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from Snes9x++ kaillera/native.cpp (same author); the n02 core in kaillera/n02 is
// Open Kaillera n02 (MIT, see kaillera/n02/LICENSE.txt).
//
// Locking: `core` guards the n02 core and the session state; `viewLock` guards what the UI reads
// (rooms, users, chat, flags). Order: core, then viewLock. Callbacks of the application are
// queued while `core` is held and called after it is released.

#include "native.h"
#include "../version.h"
#include "n02/common/k_socket.h"
#include "n02/core/p2p_core.h"
#include "n02/kcore/kaillera_core.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <thread>

namespace
{
typedef std::chrono::steady_clock Clock;

const size_t kMaxChatLines = 200;
const int kMaxPlayers = 8;
const int kMaxValueSize = 32;

enum EventType { EV_GAME, EV_CHAT, EV_DROP };
struct Event
{
	EventType type;
	std::string a, b;
	int x, y;
};

std::recursive_mutex core;
std::mutex viewLock;
std::thread worker;
std::atomic<bool> running(false);
std::vector<Event> *sink = NULL;

// ---- application information (core) ----
std::string appName = FCEUXK_KAILLERA_APP_NAME;
std::vector<std::string> games;
FK_KailleraInfos callbacks;   // string members unused here

// ---- session (core) ----
bool connected = false;      // server socket or peer socket open
bool peerMode = false;
bool hosting = false;
bool inRoom = false;
bool active = false;         // a game is running (between gameCallback and the end)
bool peerLost = false;
std::string peerLostReason;   // shown instead of the generic message
bool lobbyCompatible = true;
bool peerReady = false;
bool wasLoggedIn = false;
int player = 0, players = 0;
std::string nickname, roomName, pendingGame, pendingOwner;
Clock::time_point loginDeadline;

struct ConnectRequest
{
	bool pending;
	std::string host, nick, serverName, game, owner;
	int port, speed;
	ConnectRequest() : pending(false), port(0), speed(1) {}
};
ConnectRequest connectRequest;

// ---- UI data (viewLock) ----
FK_KNView view;
std::vector<FK_KNRoom> rooms;
std::vector<FK_KNUser> lobbyUsers, roomUsers;
std::vector<std::string> lobbyChat, roomChat;
std::string serverName, serverAddress;

void Queue(EventType type, const std::string &a, const std::string &b, int x, int y)
{
	Event e;
	e.type = type;
	e.a = a;
	e.b = b;
	e.x = x;
	e.y = y;
	if (sink)
		sink->push_back(e);
}

void Notice(const std::string &text)
{
	std::lock_guard<std::mutex> v(viewLock);
	view.notice = text;
}

void AddLine(std::vector<std::string> &chat, const std::string &line)
{
	if (chat.size() >= kMaxChatLines)
		chat.erase(chat.begin());
	chat.push_back(line);
}

bool HasGameLocked(const std::string &name)
{
	return !name.empty() && std::find(games.begin(), games.end(), name) != games.end();
}

// Copies the session flags into the view. Called with `core` held.
void Publish(void)
{
	std::lock_guard<std::mutex> v(viewLock);
	view.connected = connected;
	view.peer = peerMode;
	view.loggedIn = connected && (peerMode ? inRoom : kaillera_logged_in());
	view.inRoom = inRoom;
	view.hosting = hosting;
	view.playing = active;
	view.ready = peerReady;
	view.address = serverAddress;
	view.roomName = roomName;
	view.frameDelay = (!peerMode && active) ? kaillera_get_delay() : -1;
}

void Dispatch(const std::vector<Event> &events)
{
	if (events.empty())
		return;
	FK_KailleraInfos cb;
	{
		std::lock_guard<std::recursive_mutex> c(core);
		cb = callbacks;
	}
	for (size_t i = 0; i < events.size(); i++)
	{
		const Event &e = events[i];
		std::vector<char> a(e.a.begin(), e.a.end()), b(e.b.begin(), e.b.end());
		a.push_back(0);
		b.push_back(0);
		switch (e.type)
		{
		case EV_GAME: if (cb.gameCallback) cb.gameCallback(&a[0], e.x, e.y); break;
		case EV_CHAT: if (cb.chatReceivedCallback) cb.chatReceivedCallback(&a[0], &b[0]); break;
		case EV_DROP: if (cb.clientDroppedCallback) cb.clientDroppedCallback(&a[0], e.x); break;
		}
	}
}

// Holds `core` for one API call or worker step; the queued callbacks run after the release.
class CoreCall
{
public:
	CoreCall() : lock(core), outer(sink) { sink = &events; }
	~CoreCall()
	{
		sink = outer;
		Publish();
		if (outer)
		{
			outer->insert(outer->end(), events.begin(), events.end());
			return;
		}
		lock.unlock();
		Dispatch(events);
	}

private:
	std::unique_lock<std::recursive_mutex> lock;
	std::vector<Event> *outer;
	std::vector<Event> events;
};

void EndGame(const char *message)
{
	if (!active)
		return;
	active = false;
	peerReady = false;
	Notice(message);
}

void DropGame(void)
{
	if (!active)
		return;
	if (peerMode)
		p2p_drop_game();
	else
		kaillera_game_drop();
	EndGame("Kaillera game ended.");
}

void GameStarted(const char *game, int local, int total)
{
	// The server core passes no name (NULL): the game is the room's.
	const std::string name = (game && *game) ? std::string(game) : roomName;
	if (!inRoom || active || total < 1 || total > kMaxPlayers || local < 1 || local > total ||
		name != roomName || !HasGameLocked(name))
	{
		if (peerMode)
			p2p_drop_game();
		else
			kaillera_game_drop();
		Notice("Kaillera could not start the game (it is not in the ROM list).");
		return;
	}
	player = local;
	players = total;
	active = true;
	Notice("Kaillera game started.");
	Queue(EV_GAME, name, std::string(), local, total);
}

void DisconnectLocked(void)
{
	if (peerMode)
	{
		if (active)
			p2p_drop_game();
		EndGame("Kaillera game ended.");
		if (p2p_is_connected())
			p2p_disconnect();
		p2p_core_cleanup();
	}
	else if (connected)
	{
		if (active)
			kaillera_game_drop();
		EndGame("Kaillera game ended.");
		char quit[] = FCEUXK_KAILLERA_APP_NAME " exiting";
		kaillera_disconnect(quit);
		kaillera_core_cleanup();
	}
	active = false;
	connected = peerMode = hosting = inRoom = peerLost = peerReady = false;
	peerLostReason.clear();
	lobbyCompatible = true;
	wasLoggedIn = false;
	pendingGame.clear();
	pendingOwner.clear();
	roomName.clear();
	std::lock_guard<std::mutex> v(viewLock);
	rooms.clear();
	lobbyUsers.clear();
	roomUsers.clear();
	lobbyChat.clear();
	roomChat.clear();
	serverName.clear();
	serverAddress.clear();
}

void JoinRoomLocked(unsigned int id)
{
	if (peerMode || active || inRoom || !kaillera_logged_in())
		return;
	FK_KNRoom room;
	bool found = false;
	{
		std::lock_guard<std::mutex> v(viewLock);
		for (size_t i = 0; i < rooms.size(); i++)
		{
			if (rooms[i].id == id)
			{
				room = rooms[i];
				found = true;
				break;
			}
		}
	}
	if (!found || room.emulator != appName || !HasGameLocked(room.name))
	{
		Notice("This room's game is not in your ROM list (or it uses another emulator).");
		return;
	}
	roomName = room.name;
	hosting = false;
	kaillera_join_game(id);
}

void DoConnect(const ConnectRequest &req)
{
	DisconnectLocked();
	nickname = req.nick.substr(0, 31);
	std::vector<char> app(appName.begin(), appName.end()), nick(nickname.begin(), nickname.end()),
		host(req.host.begin(), req.host.end());
	app.push_back(0);
	nick.push_back(0);
	host.push_back(0);
	connected = kaillera_core_initialize(0, &app[0], &nick[0], (char)req.speed) &&
		kaillera_core_connect(&host[0], req.port);
	if (!connected)
	{
		kaillera_core_cleanup();
		Notice("Could not connect to " + req.host + ":" + std::to_string(req.port) + ".");
		return;
	}
	pendingGame = req.game;
	pendingOwner = req.owner;
	loginDeadline = Clock::now() + std::chrono::seconds(10);
	{
		std::lock_guard<std::mutex> v(viewLock);
		serverName = req.serverName;
		serverAddress = req.host + ":" + std::to_string(req.port);
	}
	Notice("Logging in to Kaillera...");
}

void Step(void)
{
	if (connectRequest.pending)
	{
		const ConnectRequest req = connectRequest;
		connectRequest = ConnectRequest();
		DoConnect(req);
	}
	if (peerMode)
	{
		if (!active)
			p2p_step();
		if (peerLost || (!hosting && !inRoom && !p2p_is_connected() && Clock::now() >= loginDeadline))
		{
			const std::string reason = peerLostReason.empty() ? std::string("Kaillera peer disconnected or unavailable.") : peerLostReason;
			DisconnectLocked();
			Notice(reason);
		}
		return;
	}
	if (!connected || active)
		return;
	kaillera_step(0);
	const bool loggedIn = kaillera_logged_in();
	if (loggedIn && !wasLoggedIn)
		Notice("Logged in to Kaillera.");
	wasLoggedIn = loggedIn;
	if (loggedIn && !pendingGame.empty())
	{
		unsigned int id = 0;
		bool found = false;
		{
			std::lock_guard<std::mutex> v(viewLock);
			for (size_t i = 0; i < rooms.size(); i++)
			{
				if (rooms[i].name == pendingGame && rooms[i].owner == pendingOwner && rooms[i].emulator == appName)
				{
					id = rooms[i].id;
					found = true;
					break;
				}
			}
		}
		if (found)
		{
			pendingGame.clear();
			JoinRoomLocked(id);
		}
		else if (Clock::now() >= loginDeadline)
		{
			pendingGame.clear();
			Notice("This waiting game is no longer listed on the server.");
		}
	}
	if (!loggedIn && Clock::now() >= loginDeadline)
	{
		DisconnectLocked();
		Notice("Kaillera login timed out.");
	}
}

void WorkerMain(void)
{
	while (running)
	{
		{
			CoreCall c;
			Step();
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(15));
	}
}

void UpsertUser(std::vector<FK_KNUser> &users, const FK_KNUser &user)
{
	for (size_t i = 0; i < users.size(); i++)
	{
		if (users[i].id == user.id)
		{
			users[i] = user;
			return;
		}
	}
	users.push_back(user);
}

void RemoveUser(std::vector<FK_KNUser> &users, unsigned short id)
{
	users.erase(std::remove_if(users.begin(), users.end(), [id](const FK_KNUser &u) { return u.id == id; }), users.end());
}

FK_KNUser MakeUser(unsigned short id, const char *name, int ping, int speed, int status)
{
	FK_KNUser u;
	u.id = id;
	u.name = name ? name : "";
	u.ping = ping;
	u.speed = speed;
	u.status = status;
	return u;
}

void InGameChat(const char *name, const char *message)
{
	const std::string n = name ? name : "", m = message ? message : "";
	// Lines starting with CR LF are data escapes of the sync layer, not chat for people.
	if (m.compare(0, 2, "\r\n") != 0)
	{
		std::lock_guard<std::mutex> v(viewLock);
		AddLine(roomChat, n + ": " + m);
	}
	if (active)
		Queue(EV_CHAT, n, m, 0, 0);
}
}

// ---- n02 core callbacks (global names required by the core) ----------------------------------
int PACKETLOSSCOUNT = 0;
int PACKETMISOTDERCOUNT = 0;
int PACKETINCDSCCOUNT = 0;
int PACKETIADSCCOUNT = 0;
int SOCK_RECV_PACKETS = 0;
int SOCK_RECV_BYTES = 0;
int SOCK_RECV_RETR = 0;
int SOCK_SEND_PACKETS = 0;
int SOCK_SEND_BYTES = 0;
int SOCK_SEND_RETR = 0;

void kaillera_core_debug(const char *, ...) {}
void kaillera_error_callback(const char *format, ...)
{
	char buf[256];
	va_list ap;
	va_start(ap, format);
	vsnprintf(buf, sizeof(buf), format, ap);
	va_end(ap);
	Notice(std::string("Kaillera: ") + buf);
}

void kaillera_game_add_callback(char *name, unsigned int id, char *emulator, char *owner, char *count, char state)
{
	FK_KNRoom r;
	r.id = id;
	r.name = name ? name : "";
	r.emulator = emulator ? emulator : "";
	r.owner = owner ? owner : "";
	r.players = count ? count : "1";
	r.status = state;
	std::lock_guard<std::mutex> v(viewLock);
	for (size_t i = 0; i < rooms.size(); i++)
	{
		if (rooms[i].id == id)
		{
			rooms[i] = r;
			return;
		}
	}
	rooms.push_back(r);
}
void kaillera_game_create_callback(char *name, unsigned int id, char *emulator, char *owner)
{
	kaillera_game_add_callback(name, id, emulator, owner, NULL, 0);
}
void kaillera_game_close_callback(unsigned int id)
{
	std::lock_guard<std::mutex> v(viewLock);
	rooms.erase(std::remove_if(rooms.begin(), rooms.end(), [id](const FK_KNRoom &r) { return r.id == id; }), rooms.end());
}
void kaillera_game_status_change_callback(unsigned int id, char state, int count, int total)
{
	std::lock_guard<std::mutex> v(viewLock);
	for (size_t i = 0; i < rooms.size(); i++)
	{
		if (rooms[i].id == id)
		{
			rooms[i].status = state;
			rooms[i].players = std::to_string(count) + "/" + std::to_string(total);
		}
	}
}
void kaillera_game_callback(char *game, char local, char total) { GameStarted(game, local, total); }
void kaillera_chat_callback(char *name, char *message)
{
	std::lock_guard<std::mutex> v(viewLock);
	AddLine(lobbyChat, std::string(name ? name : "") + ": " + (message ? message : ""));
}
void kaillera_motd_callback(char *name, char *message) { kaillera_chat_callback(name, message); }
void kaillera_game_chat_callback(char *name, char *message) { InGameChat(name, message); }
void kaillera_player_dropped_callback(char *name, int playerNumber)
{
	if (active)
		Queue(EV_DROP, name ? name : "", std::string(), playerNumber, 0);
}
void kaillera_end_game_callback() { EndGame("Kaillera game ended."); }
void kaillera_user_game_create_callback() { inRoom = true; Notice("Kaillera room created."); }
void kaillera_user_game_joined_callback() { inRoom = true; Notice("Kaillera room joined."); }
void kaillera_user_game_closed_callback()
{
	EndGame("Kaillera game ended.");
	inRoom = hosting = false;
	roomName.clear();
	std::lock_guard<std::mutex> v(viewLock);
	roomChat.clear();
	roomUsers.clear();
}
void kaillera_user_game_close_callback() { kaillera_user_game_closed_callback(); }
void kaillera_user_kicked_callback() { kaillera_user_game_closed_callback(); Notice("You were kicked from the room."); }
void kaillera_user_add_callback(char *name, int ping, int state, unsigned short id, char speed)
{
	std::lock_guard<std::mutex> v(viewLock);
	UpsertUser(lobbyUsers, MakeUser(id, name, ping, speed, state));
}
void kaillera_user_join_callback(char *name, int ping, unsigned short id, char speed)
{
	kaillera_user_add_callback(name, ping, 1, id, speed);
}
void kaillera_user_leave_callback(char *, char *, unsigned short id)
{
	std::lock_guard<std::mutex> v(viewLock);
	RemoveUser(lobbyUsers, id);
}
void kaillera_player_add_callback(char *name, int ping, unsigned short id, char speed)
{
	std::lock_guard<std::mutex> v(viewLock);
	UpsertUser(roomUsers, MakeUser(id, name, ping, speed, 0));
}
void kaillera_player_joined_callback(char *name, int ping, unsigned short id, char speed)
{
	kaillera_player_add_callback(name, ping, id, speed);
}
void kaillera_player_left_callback(char *, unsigned short id)
{
	std::lock_guard<std::mutex> v(viewLock);
	RemoveUser(roomUsers, id);
}
void kaillera_login_stat_callback(char *message) { Notice(message ? message : ""); }
void kaillera_game_netsync_wait_callback(int) {}

void p2p_core_debug(const char *, ...) {}
int p2p_getSelectedDelay() { return 0; }
void p2p_ping_callback(int ping)
{
	std::lock_guard<std::mutex> v(viewLock);
	if (roomUsers.size() > 1)
		roomUsers[1].ping = ping;
}
void p2p_fodipp_callback(char *) {}
void p2p_ssrv_packet_recv_callback(char *data, int size, void *sender)
{
	if (size == 7 && memcmp(data, "PINGRQ", 7) == 0)
	{
		char reply[] = "PINGRS";
		p2p_send_ssrv_packet(reply, sizeof(reply), sender);
	}
}
void p2p_peer_info_callback(char *name, char *app)
{
	lobbyCompatible = app && appName == app;
	std::lock_guard<std::mutex> v(viewLock);
	roomUsers.clear();
	roomUsers.push_back(MakeUser(0, nickname.c_str(), 0, 0, 0));
	roomUsers.push_back(MakeUser(1, name, -1, 0, 0));
}
void p2p_hosted_game_callback(char *game)
{
	const std::string name = game ? game : "";
	lobbyCompatible = HasGameLocked(name);
	roomName = name;
	if (!lobbyCompatible)
	{
		// Refuse before confirming the login, so the host never sees this peer join.
		p2p_disconnect();
		peerLost = true;
		peerLostReason = "The peer's game \"" + name + "\" is not in your ROM list.";
		Notice(peerLostReason);
		return;
	}
	std::lock_guard<std::mutex> v(viewLock);
	const std::string peerName = roomUsers.size() > 1 ? roomUsers[1].name : std::string("Host");
	roomUsers.clear();
	roomUsers.push_back(MakeUser(0, nickname.c_str(), 0, 0, 0));
	roomUsers.push_back(MakeUser(1, peerName.c_str(), -1, 0, 0));
}
void p2p_peer_joined_callback()
{
	if (!lobbyCompatible)
	{
		peerLost = true;
		peerLostReason = "The Kaillera peer uses a different game or emulator.";
		Notice(peerLostReason);
		return;
	}
	inRoom = true;
	Notice("Kaillera peer connected. Both players must select Ready.");
}
void p2p_peer_left_callback()
{
	inRoom = peerReady = false;
	EndGame("Kaillera game ended.");
	if (!hosting)
		peerLost = true;
	std::lock_guard<std::mutex> v(viewLock);
	roomUsers.clear();
	roomChat.clear();
}
void p2p_chat_callback(char *name, char *text) { InGameChat(name, text); }
void p2p_game_callback(char *game, int local, int count)
{
	if (lobbyCompatible && !active)
		GameStarted(game, local, count);
}
void p2p_client_dropped_callback(char *name, int playerNumber)
{
	if (active)
		Queue(EV_DROP, name ? name : "", std::string(), playerNumber, 0);
}
void p2p_end_game_callback() { EndGame("Kaillera game ended."); }

// ---- DLL-equivalent API -----------------------------------------------------------------------
int FK_KNGetVersion(char version[16])
{
	if (!version)
		return -1;
	snprintf(version, 16, "n02 %s", N02_VER);
	return 0;
}

int FK_KNInit(void)
{
	if (running)
		return 0;
	if (!k_socket::Initialize())
		return -1;
	running = true;
	worker = std::thread(WorkerMain);
	return 0;
}

int FK_KNShutdown(void)
{
	{
		CoreCall c;
		connectRequest = ConnectRequest();
		DisconnectLocked();
	}
	if (running)
	{
		running = false;
		if (worker.joinable())
			worker.join();
		k_socket::Cleanup();
	}
	return 0;
}

int FK_KNSetInfos(const FK_KailleraInfos *infos)
{
	if (!infos)
		return -1;
	CoreCall c;
	callbacks = *infos;
	callbacks.appName = NULL;
	callbacks.gameList = NULL;
	appName = infos->appName && *infos->appName ? std::string(infos->appName).substr(0, 127) : FCEUXK_KAILLERA_APP_NAME;
	games.clear();
	for (const char *p = infos->gameList; p && *p && games.size() < 100000; p += strlen(p) + 1)
		games.push_back(std::string(p).substr(0, 127));
	return 0;
}

int FK_KNModifyPlayValues(void *values, int size)
{
	if (!values || size < 1 || size > kMaxValueSize)
		return -1;
	CoreCall c;
	if (!active)
		return -1;
	uint8_t buffer[kMaxValueSize * kMaxPlayers];
	memset(buffer, 0, sizeof(buffer));
	memcpy(buffer, values, size);
	const int length = peerMode ? p2p_modify_play_values(buffer, size) : kaillera_modify_play_values(buffer, size);
	if (length < 0 || length > size * kMaxPlayers || length % size)
	{
		if (active)
			DropGame();
		EndGame("Kaillera connection lost.");
		return -1;
	}
	if (!active)
		return -1;   // the game ended while waiting (drop by a peer)
	memcpy(values, buffer, length);
	return length;
}

int FK_KNChatSend(const char *text)
{
	if (!text || !*text)
		return -1;
	CoreCall c;
	if (!connected || !inRoom)
		return -1;
	std::string message(text);
	message = message.substr(0, 240);
	if (peerMode)
		p2p_send_chat(message.c_str());
	else
	{
		std::vector<char> m(message.begin(), message.end());
		m.push_back(0);
		kaillera_game_chat_send(&m[0]);
	}
	return 0;
}

int FK_KNEndGame(void)
{
	CoreCall c;
	DropGame();
	return 0;
}

std::string FK_KNServerName(void)
{
	std::lock_guard<std::mutex> v(viewLock);
	return serverName;
}

std::string FK_KNServerAddress(void)
{
	std::lock_guard<std::mutex> v(viewLock);
	return serverAddress;
}

std::string FK_KNServerLabel(void)
{
	std::lock_guard<std::mutex> v(viewLock);
	if (serverName.empty() || serverName == serverAddress)
		return serverAddress;
	return serverName + " (" + serverAddress + ")";
}

// ---- lobby ------------------------------------------------------------------------------------
FK_KNView FK_KNGetView(void)
{
	std::lock_guard<std::mutex> v(viewLock);
	return view;
}

std::vector<FK_KNRoom> FK_KNRooms(void)
{
	std::lock_guard<std::mutex> v(viewLock);
	return rooms;
}

std::vector<FK_KNUser> FK_KNUsers(bool room)
{
	std::lock_guard<std::mutex> v(viewLock);
	return room ? roomUsers : lobbyUsers;
}

std::vector<std::string> FK_KNLobbyChat(void)
{
	std::lock_guard<std::mutex> v(viewLock);
	return lobbyChat;
}

std::vector<std::string> FK_KNRoomChat(void)
{
	std::lock_guard<std::mutex> v(viewLock);
	return roomChat;
}

std::vector<std::string> FK_KNGameList(void)
{
	std::lock_guard<std::recursive_mutex> c(core);
	return games;
}

bool FK_KNHasGame(const std::string &name)
{
	std::lock_guard<std::recursive_mutex> c(core);
	return HasGameLocked(name);
}

static bool ValidEndpoint(const std::string &host, int port)
{
	return !host.empty() && host.size() < 128 && port >= 1 && port <= 65535 &&
		host.find_first_of(" \t\r\n") == std::string::npos;
}

bool FK_KNConnect(const std::string &host, int port, const std::string &nick, int speed, const std::string &name)
{
	if (!ValidEndpoint(host, port) || nick.empty() || speed < 1 || speed > 6 || !running)
		return false;
	CoreCall c;
	if (active)
		return false;
	DisconnectLocked();
	connectRequest = ConnectRequest();
	connectRequest.pending = true;
	connectRequest.host = host;
	connectRequest.port = port;
	connectRequest.nick = nick;
	connectRequest.speed = speed;
	connectRequest.serverName = name;
	Notice("Connecting to " + host + ":" + std::to_string(port) + "...");
	return true;
}

bool FK_KNConnectToListing(const FK_KNListing &entry, const std::string &nick, int speed)
{
	const bool waiting = !entry.emulator.empty();
	if (waiting)
	{
		CoreCall c;
		if (entry.emulator != appName || !HasGameLocked(entry.name))
		{
			Notice("This waiting game needs " + entry.emulator + " and \"" + entry.name + "\" in your ROM list.");
			return false;
		}
	}
	if (!FK_KNConnect(entry.host, entry.port, nick, speed, waiting ? entry.server : entry.name))
		return false;
	if (waiting)
	{
		CoreCall c;
		connectRequest.game = entry.name;
		connectRequest.owner = entry.owner;
	}
	return true;
}

bool FK_KNOpenPeer(const std::string &host, int port, const std::string &nick, const std::string &game)
{
	if (port < 1 || port > 65535 || nick.empty() || !running)
		return false;
	if (!host.empty() && !ValidEndpoint(host, port))
		return false;
	CoreCall c;
	if (active)
		return false;
	if (host.empty() && !HasGameLocked(game))
	{
		Notice("Choose a game from your ROM list to host.");
		return false;
	}
	connectRequest = ConnectRequest();
	DisconnectLocked();
	nickname = nick.substr(0, 31);
	hosting = host.empty();
	std::vector<char> app(appName.begin(), appName.end()), title(game.begin(), game.end()),
		name(nickname.begin(), nickname.end()), address(host.begin(), host.end());
	app.push_back(0);
	title.push_back(0);
	name.push_back(0);
	address.push_back(0);
	if (!p2p_core_initialize(hosting, hosting ? port : 0, &app[0], &title[0], &name[0]))
	{
		hosting = false;
		Notice("Could not open UDP port " + std::to_string(port) + ".");
		return false;
	}
	peerMode = true;
	connected = true;
	if (!hosting && !p2p_core_connect(&address[0], port))
	{
		DisconnectLocked();
		Notice("Could not resolve " + host + ".");
		return false;
	}
	roomName = hosting ? game : std::string();
	loginDeadline = Clock::now() + std::chrono::seconds(10);
	{
		std::lock_guard<std::mutex> v(viewLock);
		serverName.clear();
		serverAddress = hosting ? "p2p UDP port " + std::to_string(port) : "p2p " + host + ":" + std::to_string(port);
	}
	Notice(hosting ? "Waiting for a Kaillera peer." : "Connecting to the Kaillera peer.");
	return true;
}

void FK_KNDisconnect(void)
{
	CoreCall c;
	connectRequest = ConnectRequest();
	DisconnectLocked();
	Notice("Disconnected.");
}

void FK_KNSendChat(const std::string &text, bool room)
{
	if (text.empty())
		return;
	CoreCall c;
	std::string message = text.substr(0, 240);
	if (peerMode)
	{
		if (inRoom)
			p2p_send_chat(message.c_str());
		return;
	}
	if (!connected || !kaillera_logged_in() || (room && !inRoom))
		return;
	std::vector<char> m(message.begin(), message.end());
	m.push_back(0);
	if (room)
		kaillera_game_chat_send(&m[0]);
	else
		kaillera_chat_send(&m[0]);
}

bool FK_KNCreateRoom(const std::string &game)
{
	CoreCall c;
	if (peerMode || active || inRoom || !connected || !kaillera_logged_in() || !HasGameLocked(game))
		return false;
	roomName = game;
	hosting = true;
	std::vector<char> g(game.begin(), game.end());
	g.push_back(0);
	kaillera_create_game(&g[0]);
	return true;
}

bool FK_KNJoinRoom(unsigned int id)
{
	CoreCall c;
	if (!connected)
		return false;
	JoinRoomLocked(id);
	return true;
}

void FK_KNStartGame(void)
{
	CoreCall c;
	if (!inRoom || active || !HasGameLocked(roomName))
		return;
	if (peerMode)
	{
		peerReady = !peerReady;
		p2p_set_ready(peerReady);
	}
	else if (hosting)
		kaillera_start_game();
}

void FK_KNLeaveRoom(void)
{
	CoreCall c;
	if (peerMode)
	{
		DisconnectLocked();
		return;
	}
	DropGame();
	if (inRoom)
		kaillera_leave_game();
}

void FK_KNKick(unsigned short id)
{
	CoreCall c;
	if (!connected || peerMode || !inRoom || !hosting || active)
		return;
	std::lock_guard<std::mutex> v(viewLock);
	for (size_t i = 0; i < roomUsers.size(); i++)
	{
		if (roomUsers[i].id == id && roomUsers[i].name != nickname)
		{
			kaillera_kick_user(id);
			return;
		}
	}
}

int FK_KNPing(const std::string &host, int port, int limitMs)
{
	if (!ValidEndpoint(host, port) || limitMs < 1 || limitMs > 5000)
		return -1;
	CoreCall c;
	if (active)
		return -1;
	std::vector<char> h(host.begin(), host.end());
	h.push_back(0);
	return kaillera_ping_server(&h[0], port, limitMs);
}
