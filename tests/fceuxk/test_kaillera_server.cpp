// FCEUXK native Kaillera backend test against a scripted Kaillera server (test_kaillera_server.py):
// login, lobby chat, room creation, game start through gameCallback, in-game chat through
// chatReceivedCallback, one frame through FK_KNModifyPlayValues, leaving and disconnecting.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Adapted from the Snes9x++ n02 transport test (same author).
//
// Usage: test_kaillera_server HELLO_PORT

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
std::atomic<int> gamePlayer(0), gamePlayers(0);
std::mutex lock;
std::string gameName;
std::vector<std::string> chats;
int failures = 0;

void Check(bool ok, const char *what)
{
	printf("[server] %s: %s\n", ok ? "PASS" : "FAIL", what);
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
}

int main(int argc, char **argv)
{
	if (argc != 2)
		return 2;
	const int port = atoi(argv[1]);
	Check(FK_KNInit() == 0, "init");
	FK_KailleraInfos infos;
	memset(&infos, 0, sizeof(infos));
	infos.appName = "FCEUXK 0.1";
	infos.gameList = "Test Game\0";
	infos.gameCallback = GameCallback;
	infos.chatReceivedCallback = ChatCallback;
	FK_KNSetInfos(&infos);

	Check(FK_KNConnect("127.0.0.1", port, "Player", 1, "Mock Server"), "connect request accepted");
	Check(WaitFor(5000, [] { return FK_KNGetView().loggedIn; }), "logged in");
	const std::string label = FK_KNServerLabel();
	printf("[server] label: %s\n", label.c_str());
	Check(label == "Mock Server (127.0.0.1:" + std::string(argv[1]) + ")", "server label for the movie");

	FK_KNSendChat("lobby hello", false);
	Check(WaitFor(3000, [] { std::vector<std::string> c = FK_KNLobbyChat(); return !c.empty() && c.back() == "Player: lobby hello"; }),
		"lobby chat");
	Check(!FK_KNCreateRoom("Not Listed"), "cannot create a room for a game outside the list");
	Check(FK_KNCreateRoom("Test Game"), "create room");
	Check(WaitFor(3000, [] { return FK_KNGetView().inRoom; }), "room created");
	FK_KNStartGame();
	const bool gotGame = WaitFor(3000, [] { return started.load(); });
	if (!gotGame)
	{
		const FK_KNView v = FK_KNGetView();
		printf("[server] view: inRoom %d hosting %d playing %d notice \"%s\" room \"%s\"\n", v.inRoom, v.hosting, v.playing,
			v.notice.c_str(), v.roomName.c_str());
	}
	Check(gotGame, "gameCallback called");
	{
		std::lock_guard<std::mutex> g(lock);
		Check(gameName == "Test Game" && gamePlayer == 1 && gamePlayers == 1, "gameCallback game, player 1 of 1");
	}

	Check(FK_KNChatSend("hello") == 0, "in-game chat sent");
	uint8_t frame[256] = {1, 2, 3, 4, 5};
	const int n = FK_KNModifyPlayValues(frame, 5);
	Check(n == 5 && frame[0] == 1 && frame[4] == 5, "frame values exchanged through the server");
	{
		std::lock_guard<std::mutex> g(lock);
		Check(chats.size() == 1 && chats[0] == "Player: hello", "in-game chat through chatReceivedCallback");
	}
	FK_KNLeaveRoom();
	Check(!FK_KNGetView().inRoom && !FK_KNGetView().playing, "left the room");
	FK_KNDisconnect();
	Check(!FK_KNGetView().connected, "disconnected");
	FK_KNShutdown();
	printf("[server] %s\n", failures ? "FAILED" : "ALL PASSED");
	return failures ? 1 : 0;
}
