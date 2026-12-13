// FCEUXK Win32 Kaillera: kailleraclient.dll backend for the shared Kaillera protocol
// (src/fceuxk/kaillera_sync.h), Netplay > Kaillera... and Kaillera Options...
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from the Snes9x++ Win32 Kaillera code by the same author.

#ifndef FK_KAILLERA_WIN_H
#define FK_KAILLERA_WIN_H

#include <windows.h>
#include "../common/config.h"

// fceux.cfg entries (embedded in config.cpp's table with ADDCFGSTRUCT):
// fkKailleraStateTransfer, fkKailleraSendBattery.
extern CFGSTRUCT fkKailleraConfig[];

// window.cpp: adds "Kaillera Options..." after Netplay > Kaillera... in the main menu.
void FK_KailleraWinInitMenu(HMENU menu);
// window.cpp WM_COMMAND: ID_FK_KAILLERA, ID_FK_KAILLERA_OPTIONS, and ID_FK_DISCONNECT while a
// Kaillera game runs. Returns false for ID_FK_DISCONNECT otherwise, so native netplay can take it.
bool FK_KailleraWinCommand(HWND hWnd, WORD id);
// True while the Kaillera client window is open (a game may or may not be running).
bool FK_KailleraWinClientOpen(void);
// main.cpp DoFCEUExit: true if the exit was deferred because the Kaillera client is open; the
// game ends, the client window is closed, and FCEUXK exits afterwards.
bool FK_KailleraWinDeferExit(void);
// True while a Kaillera game forces "Run in background" on (the user's setting is off).
// fk_core.cpp saves the user's value to fceux.cfg instead.
bool FK_KailleraWinForcedBackgroundRun(void);

#endif
