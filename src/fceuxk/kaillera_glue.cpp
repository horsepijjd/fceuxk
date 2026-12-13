// FCEUXK - binds the Kaillera sync protocol (kaillera_sync.cpp) to the FCEUXK session, chat and
// automatic movies. Used by the Win32 kailleraclient.dll backend and the Qt native n02 client.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).

#include "kaillera_sync.h"
#include "session.h"
#include "chat.h"
#include "automovie.h"
#include "romcatalog.h"

#include <chrono>
#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace
{
void LogTiming(void);

class SessionCore : public FK_KSyncCore
{
public:
	bool CaptureSettings(std::vector<uint8_t> &out) { return FK_SettingsCapture(out); }
	bool ApplySettings(const uint8_t *data, size_t size) { return FK_SettingsApply(data, size); }
	bool CaptureBattery(std::vector<uint8_t> &out) { return FK_SessionCaptureBatteryCompact(out); }
	bool ApplyBattery(const uint8_t *data, size_t size) { return FK_SessionApplyBattery(data, size); }
	bool ApplyState(const uint8_t *data, size_t size) { return FK_SessionApplyState(data, size); }
	void PowerCycle() { FK_SessionPowerCycle(); }
	bool RomHash(uint8_t sha256[32])
	{
		FK_LoadedRom rom;
		if (!FK_RomGetLoaded(&rom, false))
			return false;
		memcpy(sha256, rom.entry.sha256, 32);
		return true;
	}
	void SetPlayerName(int player, const char *name)
	{
		if (name && name[0])
			FK_SessionSetPlayerName(player, name);
	}
	void ChatReceive(int player, const char *name, const char *message) { FK_ChatReceive(player, name, message); }
	void ChatSystem(const char *message) { FK_ChatSystem(message); }
	void Synchronized(bool startup)
	{
		LogTiming();
		// Startup: FinishStartup power-cycled every peer and applied player 1's battery just
		// now, so the movie starts from that power-on. After a savestate FK_SessionApplyState
		// already started the new segment if it owned the movie; player 1 stopped its own movie
		// before loading the state locally.
		if (startup)
			FK_AutoMovieStartAtPowerOn();
		else if (!FK_AutoMovieIsOwned())
			FK_AutoMovieStart();
	}
};

struct Event
{
	bool chat;
	std::string nick, text;
	int player;
};

SessionCore core;
FK_KSync sync;
bool open = false;
std::string lastReason;
std::mutex eventMutex;
std::vector<Event> events;

const std::chrono::seconds kInputTimeout(30);
uint32_t testSeed = 0;
uint32_t testFrame = 0;

// Tests: FCEUXK_KAILLERA_TIMING=<file> appends one line per synchronization:
// "startup|state <ticks> <seconds> <bytes>" (bytes: the hellos of every player, or the state).
void LogTiming(void)
{
	const char *path = getenv("FCEUXK_KAILLERA_TIMING");
	if (!path || !path[0])
		return;
	FILE *f = fopen(path, "a");
	if (!f)
		return;
	const FK_KSync::SyncStats &s = sync.LastSync();
	fprintf(f, "%s %llu %.3f %u\n", s.startup ? "startup" : "state", (unsigned long long)s.ticks, s.seconds, (unsigned)s.bytes);
	fclose(f);
}

uint8_t TestPad(void)
{
	// Changes every 8 frames; Start and Select stay released.
	uint32_t x = testSeed ^ ((testFrame++ / 8) * 0x9E3779B9u);
	x ^= x >> 16;
	x *= 0x85EBCA6Bu;
	x ^= x >> 13;
	return (uint8_t)(x & 0xF3);
}

void Drain()
{
	std::vector<Event> now;
	{
		std::lock_guard<std::mutex> lock(eventMutex);
		now.swap(events);
	}
	for (size_t i = 0; i < now.size(); i++)
	{
		if (now[i].chat)
			sync.HandleChat(now[i].nick.c_str(), now[i].text.c_str());
		else if (open)
		{
			char buf[200];
			if (now[i].player >= 1)
				snprintf(buf, sizeof(buf), "Kaillera: %s (player %d) left the game.", now[i].nick.c_str(), now[i].player);
			else
				snprintf(buf, sizeof(buf), "Kaillera: %s left the game.", now[i].nick.c_str());
			FK_ChatSystem(buf);
		}
	}
}

// Session input exchanger: one Kaillera tick per emulated frame.
void Exchange(uint8_t localPad, uint8_t joy[4], void *)
{
	Drain();
	if (testSeed)
		localPad = TestPad();
	const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
	while (sync.Active())
	{
		const FK_KSync::StepResult r = sync.Step(localPad, joy);
		if (r == FK_KSync::STEP_FRAME)
			return;
		if (r == FK_KSync::STEP_ENDED)
			break;
		// STEP_WAIT (the client is still buffering) or STEP_SYNC (only if the driver emulated a
		// frame while a synchronization was due): the frame waits for its tick.
		if (std::chrono::steady_clock::now() - start > kInputTimeout)
		{
			sync.End("The Kaillera game stopped: no input from the other players for 30 seconds.");
			break;
		}
	}
	memset(joy, 0, 4);
}

bool SendChat(const char *, const char *message, void *)
{
	return sync.SendChat(message);
}

bool UiFilter(int ui, void *)
{
	if (FK_SessionUiIsStateLoad(ui))
		return sync.LocalPlayer() == 1 && sync.StateTransfersAllowed();   // BeforeStateLoad explains refusals
	return FK_SessionDefaultAllowsUI(ui);
}

bool BeforeStateLoad(void *)
{
	if (!sync.CanSendState())
	{
		FK_ChatSystem(sync.GetMode() == FK_KSync::MODE_PLAYING ? "Kaillera: wait until the last savestate reached everyone."
			: "Kaillera: savestates can be loaded once the game is synchronized.");
		return false;
	}
	// A recording movie would reject a state without its data; the segment ends here and a new
	// one starts when every player has loaded the state.
	FK_AutoMovieStop();
	return true;
}

void AfterStateLoad(bool ok, void *)
{
	if (!ok)
	{
		if (sync.Active() && !FK_AutoMovieIsOwned())
			FK_AutoMovieStart();
		return;
	}
	std::vector<uint8_t> state;
	// Smallest compression: every byte costs a Kaillera tick (205 ticks per KB).
	if (!FK_SessionCaptureState(state, 9) || !sync.SendState(state))
		sync.End("Could not send the loaded savestate to the other players.");
}

void SessionEnded(void *)
{
	sync.End("The game was closed.");
}
}

bool FK_KailleraBegin(const FK_KSyncTransport &transport, const FK_KailleraGame &game, std::string *error)
{
	std::string dummy;
	std::string &err = error ? *error : dummy;
	if (open)
	{
		err = "A Kaillera game is already running.";
		return false;
	}
	if (game.playerCount < 1 || game.playerCount > FK_MAX_PLAYERS)
	{
		char buf[120];
		snprintf(buf, sizeof(buf), "This Kaillera game has %d players; FCEUXK supports 1 to %d.", game.playerCount, FK_MAX_PLAYERS);
		err = buf;
		return false;
	}
	if (game.localPlayer < 0 || game.localPlayer > game.playerCount)
	{
		err = "The Kaillera client reported an invalid player number.";
		return false;
	}
	if (!FK_SessionBegin(FK_SESSION_KAILLERA, game.localPlayer, game.playerCount, game.localPlayer == 1))
	{
		err = "Could not start the online session (is a game loaded?).";
		return false;
	}
	FK_SessionSetServerLabel(game.serverLabel.c_str());
	if (game.localPlayer >= 1)
		FK_SessionSetPlayerName(game.localPlayer, game.nickname.c_str());

	FK_KSyncOptions options;
	options.localPlayer = game.localPlayer;
	options.playerCount = game.playerCount;
	options.allowStateTransfer = game.allowStateTransfer;
	options.sendBattery = game.sendBattery;
	options.nickname = FK_SessionGetPlayerName(game.localPlayer);   // cleaned and cut
	{
		std::lock_guard<std::mutex> lock(eventMutex);
		events.clear();
	}
	if (!sync.Start(transport, &core, options, &err))
	{
		FK_SessionEnd();
		return false;
	}
	open = true;
	lastReason.clear();
	FK_SessionSetInputExchanger(Exchange, NULL);
	FK_SessionSetUiFilter(UiFilter, NULL);
	FK_SessionSetStateLoadHooks(BeforeStateLoad, AfterStateLoad, NULL);
	FK_SessionSetEndedCallback(SessionEnded, NULL);
	FK_ChatSetSender(SendChat, NULL);
	char msg[160];
	if (game.localPlayer >= 1)
		snprintf(msg, sizeof(msg), "Kaillera: you are player %d of %d. Synchronizing...", game.localPlayer, game.playerCount);
	else
		snprintf(msg, sizeof(msg), "Kaillera: watching a %d-player game. Synchronizing...", game.playerCount);
	FK_ChatSystem(msg);
	return true;
}

bool FK_KailleraActive(void)
{
	return open && sync.Active();
}

bool FK_KailleraSessionOpen(void)
{
	return open;
}

bool FK_KailleraWantsFrame(void)
{
	return open && sync.WantsFrame();
}

int FK_KailleraSyncStep(void)
{
	Drain();
	if (!open || !sync.Active())
		return FK_KSync::STEP_ENDED;
	if (sync.WantsFrame())
		return FK_KSync::STEP_FRAME;   // frames are stepped by the input exchanger
	uint8_t joy[4];
	return sync.Step(0, joy);
}

void FK_KailleraPoll(void)
{
	Drain();
}

void FK_KailleraRequestEnd(const char *reason)
{
	if (open)
		sync.End(reason ? reason : "You left the Kaillera game.");
}

void FK_KailleraEnd(void)
{
	if (!open)
		return;
	Drain();
	if (sync.Active())
		sync.End("The Kaillera game was closed.");
	lastReason = sync.EndReason();
	open = false;
	FK_SessionSetEndedCallback(NULL, NULL);
	FK_ChatSetSender(NULL, NULL);
	FK_SessionEnd();   // restores input, settings, cheats; stops the automatic movie
	std::lock_guard<std::mutex> lock(eventMutex);
	events.clear();
}

std::string FK_KailleraEndReason(void)
{
	return open ? sync.EndReason() : lastReason;
}

std::string FK_KailleraStatusText(void)
{
	if (!open || !sync.Active())
		return std::string();
	const FK_KSync::Mode mode = sync.GetMode();
	if (mode != FK_KSync::MODE_STARTUP && mode != FK_KSync::MODE_TRANSFER)
		return std::string();
	uint64_t done = 0, total = 0;
	bool sending = false;
	sync.Progress(&done, &total, &sending);
	const int percent = total ? (int)(done * 100 / total) : 0;
	char buf[120];
	if (mode == FK_KSync::MODE_STARTUP)
		snprintf(buf, sizeof(buf), "Kaillera: synchronizing %d%%", percent);
	else
		snprintf(buf, sizeof(buf), "Kaillera: %s savestate %d%%", sending ? "sending" : "receiving", percent);
	return buf;
}

void FK_KailleraReceiveChat(const char *nick, const char *text)
{
	if (!text)
		return;
	Event e;
	e.chat = true;
	e.nick = nick ? nick : "";
	e.text = text;
	e.player = 0;
	std::lock_guard<std::mutex> lock(eventMutex);
	if (events.size() < 256)
		events.push_back(e);
}

void FK_KailleraSetTestInput(uint32_t seed)
{
	testSeed = seed;
	testFrame = 0;
}

void FK_KailleraPlayerDropped(const char *nick, int player)
{
	Event e;
	e.chat = false;
	e.nick = nick ? nick : "?";
	if (e.nick.size() > FK_NAME_MAX)
		e.nick.resize(FK_NAME_MAX);
	e.player = player;
	std::lock_guard<std::mutex> lock(eventMutex);
	if (events.size() < 256)
		events.push_back(e);
}
