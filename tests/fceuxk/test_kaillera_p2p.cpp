// FCEUXK native Kaillera backend test: two processes play a peer-to-peer game over loopback
// through the DLL-equivalent API (FK_KNSetInfos, gameCallback, FK_KNModifyPlayValues,
// FK_KNChatSend, FK_KNEndGame, clientDroppedCallback). Run by run_kaillera_p2p.sh.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
//
// Usage: test_kaillera_p2p host PORT | join HOST PORT | joinbad HOST PORT | joinonly HOST PORT GAME

#include "../../src/fceuxk/kaillera/native.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>

namespace
{
std::atomic<bool> started(false);
std::atomic<int> gamePlayer(0), gamePlayers(0), drops(0);
std::mutex lock;
std::string gameName;
std::vector<std::string> chats;
int failures = 0;
const char *role = "";

void Check(bool ok, const char *what)
{
	printf("[%s] %s: %s\n", role, ok ? "PASS" : "FAIL", what);
	fflush(stdout);
	if (!ok)
		failures++;
}

int GameCallback(char *game, int player, int numplayers)
{
	{
		std::lock_guard<std::mutex> g(lock);
		gameName = game;
	}
	gamePlayer = player;
	gamePlayers = numplayers;
	started = true;
	return 0;
}

void ChatCallback(char *nick, char *text)
{
	std::lock_guard<std::mutex> g(lock);
	chats.push_back(std::string(nick) + ": " + text);
}

void DropCallback(char *, int)
{
	drops++;
}

bool WaitFor(int ms, bool (*cond)(void))
{
	for (int i = 0; i < ms / 10; i++)
	{
		if (cond())
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	return cond();
}

bool HasChat(const std::string &line)
{
	std::lock_guard<std::mutex> g(lock);
	for (size_t i = 0; i < chats.size(); i++)
		if (chats[i] == line)
			return true;
	return false;
}
}

int main(int argc, char **argv)
{
	if (argc < 3)
	{
		fprintf(stderr, "usage: %s host PORT | join HOST PORT | joinbad HOST PORT\n", argv[0]);
		return 2;
	}
	const std::string mode = argv[1];
	const bool host = mode == "host";
	role = host ? "host" : mode.c_str();
	const std::string address = host ? std::string() : argv[2];
	const int port = atoi(argv[host ? 2 : 3]);

	Check(FK_KNInit() == 0, "init");
	char version[16];
	Check(FK_KNGetVersion(version) == 0 && strncmp(version, "n02 ", 4) == 0, "version string");

	FK_KailleraInfos infos;
	memset(&infos, 0, sizeof(infos));
	infos.appName = "FCEUXK 0.1";
	static const char goodList[] = "Test Game\0Other Game\0";
	static const char badList[] = "Other Game\0";
	std::string onlyList;
	if (mode == "joinonly")
	{
		if (argc < 5)
			return 2;
		onlyList = std::string(argv[4]) + std::string(1, '\0');
	}
	infos.gameList = mode == "joinbad" ? badList : mode == "joinonly" ? onlyList.c_str() : goodList;
	infos.gameCallback = GameCallback;
	infos.chatReceivedCallback = ChatCallback;
	infos.clientDroppedCallback = DropCallback;
	Check(FK_KNSetInfos(&infos) == 0, "set infos");
	if (mode == "joinonly")
		Check(FK_KNHasGame(argv[4]) && FK_KNGameList().size() == 1u, "game list parsed");
	else
		Check(FK_KNHasGame("Test Game") == (mode != "joinbad") && FK_KNGameList().size() == (mode == "joinbad" ? 1u : 2u),
			"game list parsed");

	uint8_t buf[256];
	Check(FK_KNModifyPlayValues(buf, 2) == -1, "no game: modifyPlayValues returns -1");
	Check(FK_KNModifyPlayValues(buf, 0) == -1 && FK_KNModifyPlayValues(buf, 33) == -1, "invalid sizes rejected");
	Check(!FK_KNOpenPeer("", port, "Alice", "Not Listed"), "cannot host a game outside the list");

	const char *nick = host ? "Alice" : "Bob";
	Check(FK_KNOpenPeer(address, port, nick, host ? "Test Game" : ""), "open peer");
	const std::string label = FK_KNServerLabel();
	printf("[%s] label: %s\n", role, label.c_str());
	Check(host ? label == "p2p UDP port " + std::to_string(port) : label == "p2p " + address + ":" + std::to_string(port),
		"server label for the movie");

	if (mode == "joinbad")
	{
		// The host's game is not in our list: the client must refuse and disconnect.
		const bool joined = WaitFor(4000, [] { return FK_KNGetView().inRoom; });
		Check(!joined, "peer with a game outside the list is not joined");
		Check(WaitFor(12000, [] { return !FK_KNGetView().connected; }), "refused peer disconnects");
		printf("[%s] notice: %s\n", role, FK_KNGetView().notice.c_str());
		Check(FK_KNGetView().notice.find("not in your ROM list") != std::string::npos, "refusal reason shown");
		FK_KNShutdown();
		printf("[%s] %s\n", role, failures ? "FAILED" : "ALL PASSED");
		return failures ? 1 : 0;
	}

	if (mode == "joinonly")
	{
		// Used by run_qt_ui_smoke.sh: the FCEUXK Qt dialog hosts; this client joins, selects Ready
		// and checks that the dialog's game list and appName led to a game start.
		Check(WaitFor(30000, [] { return FK_KNGetView().inRoom; }), "joined the dialog's peer-to-peer game");
		FK_KNStartGame();
		Check(WaitFor(30000, [] { return started.load(); }), "gameCallback after both players are ready");
		{
			std::lock_guard<std::mutex> g(lock);
			printf("[%s] game \"%s\", player %d of %d\n", role, gameName.c_str(), gamePlayer.load(), gamePlayers.load());
			Check(gameName == argv[4] && gamePlayer == 2 && gamePlayers == 2, "game from the dialog's ROM list, player 2 of 2");
		}
		for (int i = 0; i < 2000 && FK_KNModifyPlayValues(buf, 2) >= 0; i++)
			;
		Check(!FK_KNGetView().playing, "game ended by the host");
		FK_KNShutdown();
		printf("[%s] %s\n", role, failures ? "FAILED" : "ALL PASSED");
		return failures ? 1 : 0;
	}

	Check(WaitFor(host ? 30000 : 10000, [] { return FK_KNGetView().inRoom; }), "peers connected");
	FK_KNStartGame();   // Ready
	Check(FK_KNGetView().ready, "ready set");
	Check(WaitFor(10000, [] { return started.load(); }), "gameCallback called");
	{
		std::lock_guard<std::mutex> g(lock);
		Check(gameName == "Test Game", "gameCallback game name");
	}
	Check(gamePlayer == (host ? 1 : 2) && gamePlayers == 2, "gameCallback player number and count");
	Check(FK_KNGetView().playing, "view shows the game running");

	// Each player sends {player, frame}. Frames arrive in lockstep after the input delay.
	int delayFrames = 0, received = 0, badFrames = 0, ended = -1;
	const int kFrames = 300;
	for (int frame = 0; frame < kFrames + 400; frame++)
	{
		if (host && frame == kFrames)
		{
			Check(FK_KNEndGame() == 0, "host ends the game");
			ended = frame;
			break;
		}
		if (frame == 60)
			FK_KNChatSend(host ? "hello from Alice" : "hi Alice");
		memset(buf, 0xEE, sizeof(buf));
		buf[0] = (uint8_t)(host ? 1 : 2);
		buf[1] = (uint8_t)frame;
		const int n = FK_KNModifyPlayValues(buf, 2);
		if (n < 0)
		{
			ended = frame;
			break;
		}
		if (n == 0)
		{
			if (received == 0)
				delayFrames++;
			else
				badFrames++;
			continue;
		}
		// 4 bytes: player 1's pair then player 2's pair, both for the same frame.
		if (n != 4 || buf[0] != 1 || buf[2] != 2 || buf[1] != (uint8_t)received || buf[3] != (uint8_t)received)
		{
			if (badFrames < 5)
				printf("[%s] frame %d: n=%d %02x %02x %02x %02x (expected frame %d)\n", role, frame, n, buf[0], buf[1], buf[2], buf[3], received);
			badFrames++;
		}
		received++;
	}
	printf("[%s] input delay %d frames, %d frames received, game ended at frame %d\n", role, delayFrames, received, ended);
	Check(delayFrames >= 1 && delayFrames < 30, "a few frames of input delay first");
	Check(received >= kFrames - 30 && badFrames == 0, "every frame has both players' values in order");
	if (!host)
	{
		Check(ended >= kFrames - 30 && ended < kFrames + 400, "guest sees the game end (modifyPlayValues -1)");
		Check(drops > 0, "clientDroppedCallback when the host ends the game");
	}
	Check(WaitFor(3000, [] { return !FK_KNGetView().playing; }), "view shows the game ended");
	Check(HasChat(host ? "Bob: hi Alice" : "Alice: hello from Alice"), "peer's chat received through chatReceivedCallback");
	Check(HasChat(host ? "Alice: hello from Alice" : "Bob: hi Alice"), "own chat echoed");
	std::vector<std::string> room = FK_KNRoomChat();
	Check(!room.empty(), "room chat list for the dialog");

	if (!host)
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
	else
		WaitFor(3000, [] { return !FK_KNGetView().inRoom; });
	FK_KNShutdown();
	Check(!FK_KNGetView().connected, "disconnected after shutdown");
	printf("[%s] %s\n", role, failures ? "FAILED" : "ALL PASSED");
	return failures ? 1 : 0;
}
