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

#include "../types.h"
#include "../movie.h"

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

void FK_HookPoll(void)
{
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
