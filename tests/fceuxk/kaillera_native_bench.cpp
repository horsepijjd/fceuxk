// FCEUXK native Kaillera client benchmark against a real Kaillera server (e.g. EmuLinker-K):
// logs in, creates or joins a room, starts the game (creator) and calls FK_KNModifyPlayValues
// with a fixed 5-byte value: back-to-back with varying data (like a transfer), back-to-back with
// constant data (like idle padding) and at 60 calls/s. Every tick is written to a trace file so
// the players' traces can be compared (the same Kaillera tick must hold the same values).
// The counterpart of kspeed's kdllbench for the real kailleraclient.dll.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
//
// Usage: kaillera_native_bench create|join HOST PORT NICK GAME PLAYERS SPEED CALLS TRACE

#include "../../src/fceuxk/kaillera/native.h"

#include <atomic>
#include <chrono>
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
FILE *trace = NULL;
int phaseNo = 0;

int GameCallback(char *, int player, int numplayers)
{
	gamePlayer = player;
	gamePlayers = numplayers;
	started = true;
	return 0;
}

void ChatCallback(char *nick, char *text)
{
	printf("chat <%s> %s\n", nick, text[0] == '\r' ? "(hidden)" : text);
	fflush(stdout);
}

double Now()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool Phase(const char *name, int player, int count, int pace, bool vary)
{
	uint8_t buf[5 * 8];
	int zeros = 0, ticks = 0, firstTick = -1, mismatches = 0;
	const double start = Now();
	uint32_t x = 0x12345678u * (uint32_t)player;
	for (int i = 0; i < count; i++)
	{
		if (pace)
		{
			const double due = start + (double)i / pace;
			while (Now() < due)
				std::this_thread::sleep_for(std::chrono::microseconds(200));
		}
		memset(buf, 0, sizeof(buf));
		buf[0] = (uint8_t)player;
		if (vary)
		{
			x = x * 1664525u + 1013904223u;
			memcpy(buf + 1, &x, 4);
		}
		else
			buf[1] = 0xAA;
		const int r = FK_KNModifyPlayValues(buf, 5);
		if (r < 0)
		{
			printf("%s: call %d returned %d (game over)\n", name, i, r);
			return false;
		}
		if (r == 0)
		{
			zeros++;
			continue;
		}
		if (firstTick < 0)
			firstTick = i;
		ticks++;
		fprintf(trace, "%d %d %d", phaseNo, i, r);
		for (int k = 0; k < r; k++)
			fprintf(trace, " %02x", buf[k]);
		fprintf(trace, "\n");
		for (int s = 0; s < r / 5; s++)
		{
			if (buf[s * 5] != s + 1)
				mismatches++;
		}
	}
	phaseNo++;
	const double secs = Now() - start;
	printf("%s: %d calls in %.3f s = %.1f calls/s; %d returned 0 (first data at call %d), %d ticks, %d slots without the player's id\n",
		name, count, secs, count / secs, zeros, firstTick, ticks, mismatches);
	fflush(stdout);
	return true;
}

template <class F> bool WaitFor(int ms, F cond)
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
	if (argc != 10)
	{
		fprintf(stderr, "usage: kaillera_native_bench create|join HOST PORT NICK GAME PLAYERS SPEED CALLS TRACE\n");
		return 2;
	}
	const bool create = !strcmp(argv[1], "create");
	const std::string host = argv[2], nick = argv[4], game = argv[5];
	const int port = atoi(argv[3]), players = atoi(argv[6]), speed = atoi(argv[7]), calls = atoi(argv[8]);
	trace = fopen(argv[9], "w");
	if (!trace || FK_KNInit() != 0)
		return 3;
	std::vector<char> list(game.begin(), game.end());
	list.push_back(0);
	list.push_back(0);
	FK_KailleraInfos infos;
	memset(&infos, 0, sizeof(infos));
	infos.appName = (char *)"FCEUXK 0.1";
	infos.gameList = &list[0];
	infos.gameCallback = GameCallback;
	infos.chatReceivedCallback = ChatCallback;
	FK_KNSetInfos(&infos);
	if (!FK_KNConnect(host, port, nick, speed, "bench") || !WaitFor(10000, [] { return FK_KNGetView().loggedIn; }))
	{
		printf("login failed: %s\n", FK_KNGetView().notice.c_str());
		return 4;
	}
	if (create)
	{
		FK_KNCreateRoom(game);
		if (!WaitFor(5000, [] { return FK_KNGetView().inRoom; }))
			return 5;
		printf("room created, waiting for %d players\n", players);
		fflush(stdout);
		if (!WaitFor(120000, [players] { return (int)FK_KNUsers(true).size() >= players; }))
			return 6;
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		FK_KNStartGame();
	}
	else
	{
		const bool found = WaitFor(30000, [&game] {
			const std::vector<FK_KNRoom> rooms = FK_KNRooms();
			for (size_t i = 0; i < rooms.size(); i++)
			{
				if (rooms[i].name == game && rooms[i].status == 0)
				{
					FK_KNJoinRoom(rooms[i].id);
					return true;
				}
			}
			return false;
		});
		if (!found || !WaitFor(5000, [] { return FK_KNGetView().inRoom; }))
			return 7;
		printf("joined\n");
		fflush(stdout);
	}
	if (!WaitFor(120000, [] { return started.load(); }))
		return 8;
	const int p = gamePlayer;
	printf("game started: player %d of %d\n", p, gamePlayers.load());
	fflush(stdout);
	bool ok = Phase("varying back-to-back", p, calls, 0, true) && Phase("constant back-to-back", p, calls, 0, false) &&
		Phase("varying 60/s", p, 300, 60, true) && Phase("varying back-to-back 2", p, calls, 0, true);
	if (ok)
		FK_KNChatSend("bench done");
	Phase("constant 60/s tail", p, 120, 60, false);
	FK_KNEndGame();
	fclose(trace);
	printf("game ended\n");
	FK_KNLeaveRoom();
	FK_KNDisconnect();
	FK_KNShutdown();
	return ok ? 0 : 1;
}
