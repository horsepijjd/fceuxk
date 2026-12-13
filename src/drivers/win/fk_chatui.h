// FCEUXK Win32 Chat window: a resizable, modeless window with the chat transcript of the core
// (src/fceuxk/chat.h FK_ChatHistory*: lobby and game chat of native netplay and Kaillera,
// Matterbridge, offline chat, system lines and the subtitles of a movie being played back) and
// an input line. Netplay > Chat Window opens it; it opens by itself when a native netplay session
// starts if "Open the chat window automatically during netplay" is on.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).

#ifndef FK_CHATUI_WIN_H
#define FK_CHATUI_WIN_H

#include <windows.h>

// Shows the Chat window. activate: bring it to the front with the keyboard in the input line;
// otherwise it appears without taking the focus from the game.
void FK_ChatWinShow(bool activate);
// Message pump (via FK_NetWinDialogMessage): dialog keys of the Chat window. True if handled.
bool FK_ChatWinDialogMessage(MSG *msg);
// Main loop (via FK_NetWinPoll): new transcript lines, input state, automatic opening.
void FK_ChatWinPoll(void);
// keyboard.cpp: true while the Chat window is the active window. Keys typed there must not reach
// the game or hotkeys, even with background input enabled.
bool FK_ChatWinHasKeyboard(void);

#endif
