// FCEUXK - calls from the FCEUX core into the FCEUXK modules.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).

#include "hooks.h"
#include "session.h"
#include "chat.h"
#include "automovie.h"
#include "matterbridge.h"
#include "romcatalog.h"
#include "selftest.h"
#include "netglue.h"
#include "sha256.h"

#include "../types.h"
#include "../fceu.h"
#include "../movie.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void FK_SessionEndByCore(void);              // session.cpp
void FK_SessionOnMoviePlaybackStarted(void);
void FK_SessionOnGameClosed(void);

void FK_HookGameLoaded(void)
{
	FK_RomCatalogOnGameChanged();
	FK_AutoMovieOnGameLoaded();
}

void FK_HookGameClosing(void)
{
	// The session belongs to the game. Ending it restores the user's input and settings while
	// the save-prevention flags are still set, so the cartridge close below cannot write a
	// foreign save.
	FK_SessionEndByCore();
	FK_ChatFlushMovie();
	FK_AutoMovieStop();
	FK_ChatOnGameClosed();
}

void FK_HookGameClosed(void)
{
	FK_SessionOnGameClosed();
	FK_AutoMovieOnGameClosed();
	FK_RomCatalogOnGameChanged();
}

void FK_HookMoviePlaybackStarted(void)
{
	FK_SessionOnMoviePlaybackStarted();
}

void FK_HookMovieSubtitle(const char *text)
{
	FK_ChatLog(FK_CHAT_LINE_MOVIE, text);   // recorded chat, for the Chat window
}

namespace
{
// FCEUXK_MOVIE_TRACE (tests): the movie frame counter and mode when the frame started.
bool traceChecked = false;
FILE *traceFile = NULL;
bool tracePlaying = false;
int traceFrame = 0;
bool traceEnded = false;
}

void FK_HookPoll(void)
{
	if (!traceChecked)
	{
		traceChecked = true;
		const char *path = getenv("FCEUXK_MOVIE_TRACE");
		if (path && path[0])
			traceFile = fopen(path, "w");
	}
	if (traceFile)
	{
		tracePlaying = FCEUMOV_Mode(MOVIEMODE_PLAY);
		traceFrame = currFrameCounter;
	}
	FK_MatterbridgeUpdate();
	FK_AutoMoviePoll();
	FK_ChatPoll();
	FK_SelfTestPoll();
}

void FK_HookDraw(uint8_t *XBuf)
{
	FK_ChatDraw(XBuf);
}

void FK_HookShutdown(void)
{
	FK_NetEnd("The emulator is closing.");
	FK_SessionEndByCore();
	FK_MatterbridgeShutdown();
}

void FK_HookLocalInput(uint8_t joy[4])
{
	// Keys typed into the chat prompt must not reach the game, including Enter (often Start)
	// still held when the prompt closes: after closing, pads stay idle until all are released.
	static bool holdUntilRelease = false;
	if (FK_ChatPromptActive())
		holdUntilRelease = true;
	else if (holdUntilRelease && !(joy[0] | joy[1] | joy[2] | joy[3]))
		holdUntilRelease = false;
	if (holdUntilRelease)
		memset(joy, 0, 4);
}

bool FK_HookEmuCommandsAllowed(void)
{
	return !FK_ChatPromptActive();
}

bool FK_HookSilentFrame(void)
{
	return FK_NetSilentFrame();
}

void FK_HookFrameDone(void)
{
	if (!traceFile || !GameInfo || !tracePlaying)
		return;
	if (currFrameCounter == traceFrame + 1 && FCEUMOV_Mode(MOVIEMODE_PLAY))   // a frame with movie input
	{
		// The hashes of the Kaillera trace (CRC-32 of RAM and the battery blob) and of the
		// netplay test log (FNV-1a of RAM, and of the battery blob for its "W" lines).
		uint32_t crc = FK_Crc32(0, RAM, 0x800);
		std::vector<uint8_t> battery;
		uint32_t fnvBattery = 0;
		if (FK_SessionCaptureBattery(battery) && !battery.empty())
		{
			crc = FK_Crc32(crc, &battery[0], battery.size());
			fnvBattery = 2166136261u;
			for (size_t i = 0; i < battery.size(); i++)
				fnvBattery = (fnvBattery ^ battery[i]) * 16777619u;
		}
		uint32_t fnv = 2166136261u;
		for (int i = 0; i < 0x800; i++)
			fnv = (fnv ^ RAM[i]) * 16777619u;
		fprintf(traceFile, "F %d %08x %08x %08x\n", traceFrame, crc, fnv, fnvBattery);
		traceEnded = false;
	}
	if (!FCEUMOV_Mode(MOVIEMODE_PLAY) && !traceEnded)
	{
		traceEnded = true;
		fprintf(traceFile, "END %d\n", traceFrame);
	}
	fflush(traceFile);
}