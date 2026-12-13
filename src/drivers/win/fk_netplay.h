// FCEUXK Win32 native netplay: the Network Play dialog (FCEUX's NETMOO, reworked), Netplay
// Encryption, Advanced Encryption and Waiting Games dialogs, the fk* options in fceux.cfg, and
// the main-loop glue for src/fceuxk/netglue.h.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL.

#ifndef FK_NETPLAY_WIN_H
#define FK_NETPLAY_WIN_H

#include <windows.h>
#include "../common/config.h"

// fceux.cfg entries (config.cpp embeds NetplayConfig, declared in netplay.h).
extern CFGSTRUCT NetplayConfig[];

// The Network Play window (NULL when closed). Netplay > Network Play... and Config > Network Play.
extern HWND netwin;
void ShowNetplayConsole(void);

// main.cpp message pump: dialog keyboard handling for the netplay windows. True if handled.
bool FK_NetWinDialogMessage(MSG *msg);

// main.cpp main loop, every iteration (with or without a game): netplay events, game start.
void FK_NetWinPoll(void);
// main.cpp: FK_NetEmulate returned false (waiting for remote input). Keeps the window and
// hotkeys responsive without emulating.
void FK_NetWinStalled(void);

// window.cpp WM_COMMAND: ID_FK_NETPLAY, ID_FK_ENCRYPTION, ID_FK_WAITING_GAMES, and
// ID_FK_DISCONNECT while native netplay is active (false otherwise, so Kaillera can take it).
bool FK_NetWinCommand(HWND hWnd, WORD id);

// main.cpp and window.cpp (WM_COPYDATA from a second instance): an fceuxk:// link given as the
// file argument (net::IsJoinLink). Opens Network Play in Join mode with the link's address and
// transport filled in; the user presses Connect. A malformed link shows a message.
void FK_NetWinOpenLink(const char *link);
// True when text is an fceuxk:// link rather than a file name.
bool FK_NetWinIsLink(const char *text);

// True while a netplay game forces "Run in background" on (the user's setting is off).
// fk_core.cpp saves the user's value to fceux.cfg instead.
bool FK_NetWinForcedBackgroundRun(void);

#endif
