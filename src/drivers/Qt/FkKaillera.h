// FCEUXK Qt Kaillera games: the native n02 client (fceuxk/kaillera/native.h) as the transport of
// the shared Kaillera sync protocol (fceuxk/kaillera_sync.h), the same protocol the Win32
// kailleraclient.dll build uses, so Qt and Win32 players can share a game.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
//
// Threads
//  * gameCallback (n02 network thread) hands the game to the GUI thread, which loads the ROM
//    from the catalog and starts the sync protocol (FK_KailleraBegin) under the emulator lock.
//  * The emulator thread then runs the game: fceuWrapperUpdate calls FkQtKailleraEmuStep with
//    the emulator lock held. Synchronization ticks (startup, savestate transfers) run there
//    without emulation or throttling; frames run through the normal frame path, whose input
//    exchanger makes one Kaillera tick per frame.
//  * The game ends on the emulator thread (FK_KailleraEnd, FK_KNEndGame) when the client ends it
//    (leave, drop, connection lost), on Netplay > Disconnect, when the ROM is closed, on a
//    protocol error, or when FCEUXK exits.

#ifndef FK_QT_KAILLERA_H
#define FK_QT_KAILLERA_H

#include <string>

class Config;
class consoleWin_t;

// FkQtBuildNetplayMenu: installs the n02 callbacks; starts the test driver (FCEUXK_KAILLERA_AUTO).
void FkQtKailleraInit(consoleWin_t *win);

enum FkQtKailleraStep
{
	FKQT_KAILLERA_IDLE = 0,   // no Kaillera game: the normal emulation loop
	FKQT_KAILLERA_FRAME,      // emulate one frame, then call FkQtKailleraAfterFrame (lock held)
	FKQT_KAILLERA_TICK        // a synchronization tick ran: unlock, then call FkQtKailleraAfterTick
};
// Emulator thread, emulator lock held (fceuWrapperUpdate).
int FkQtKailleraEmuStep(void);
void FkQtKailleraAfterFrame(void);
void FkQtKailleraAfterTick(void);   // without the lock

// True while a Kaillera game is open (between the game start and its end). Any thread.
bool FkQtKailleraGameOpen(void);
// Asks the emulator thread to end the Kaillera game. False if none is open. Any thread.
bool FkQtKailleraRequestEnd(const char *reason);
// consoleWin_t::closeApp (GUI thread): ends a running game and waits up to three seconds.
void FkQtKailleraShutdown(void);

// Options (fceux.cfg: SDL.FkKailleraNickname, SDL.FkKailleraStateTransfer, SDL.FkKailleraSendBattery).
void FkQtKailleraAddConfigOptions(Config *config);
void FkQtKailleraLoadConfig(Config *config);
void FkQtKailleraSaveConfig(Config *config);
// Nickname for Kaillera: the one last used in the Kaillera dialog, else nick= from n02.ini
// (beside the program, then the ROM folder), else the netplay nickname. GUI thread.
std::string FkQtKailleraNickname(void);
void FkQtKailleraSetNickname(const std::string &nick);
bool FkQtKailleraStateTransfer(void);
void FkQtKailleraSetStateTransfer(bool allow);
bool FkQtKailleraSendBattery(void);
void FkQtKailleraSetSendBattery(bool send);

#endif
