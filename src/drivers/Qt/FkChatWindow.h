// FCEUXK Qt Chat window: a resizable, modeless window with the chat transcript of the core
// (src/fceuxk/chat.h FK_ChatHistory*: lobby and game chat of native netplay and Kaillera,
// Matterbridge, offline chat, system lines and the subtitles of a movie being played back) and an
// input line. Netplay > Chat Window opens it; it opens by itself when a native netplay session
// starts if "Open the chat window automatically during netplay" is on. Mirrors
// drivers/win/fk_chatui.cpp. Widgets: fkChatWindow, fkChatLog, fkChatInput, fkChatSend.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
//
// Threads: the window lives on the GUI thread and reads the transcript without the emulator lock
// (the transcript is thread-safe). Sending takes the emulator lock. Whether a line can be sent is
// computed on the emulator thread (FkQtChatWindowEmuPoll).

#ifndef FK_QT_CHAT_WINDOW_H
#define FK_QT_CHAT_WINDOW_H

class QWidget;
class consoleWin_t;

// GUI thread. activate: bring it to the front with the keyboard in the input line; otherwise it
// appears without taking the focus from the game.
void FkQtOpenChatWindow(QWidget *parent, bool activate);
// FkQtBuildNetplayMenu (GUI thread): starts the timer that opens the window automatically and
// shows new transcript lines.
void FkQtChatWindowInit(consoleWin_t *win);
// Emulator thread, emulator lock held (FkQtNetEmuPoll): updates whether a line can be sent.
void FkQtChatWindowEmuPoll(void);

#endif
