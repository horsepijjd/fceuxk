// FCEUXK Qt native netplay: the driver side of fceuxk/netglue.h (emulator-thread polling, ROM
// loading, event listener, end requests) and the netplay options in fceux.cfg (SDL.FkNet*).
// Dialogs: FkNetplayDialog.h.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL.
//
// Threads
//  * The emulator thread drives netglue: fceuWrapperUpdate calls FkQtNetEmuPoll (FK_NetPoll)
//    every iteration with the emulator lock held, and runs frames with FK_NetEmulate while
//    FK_NetInGame().
//  * The GUI thread calls the lobby functions of netglue with the emulator lock held, except
//    FK_NetEnd: it asks the emulator thread through FkQtNetRequestEnd, because a ROM load that a
//    game start requested may be running on the GUI thread at that moment.
//  * The netglue listener posts every event to the GUI thread.
//  * A ROM that the host's game needs (found in the ROM folder or transferred) is loaded on the
//    GUI thread: the emulator thread releases the emulator lock and waits for it.

#ifndef FK_QT_NETPLAY_H
#define FK_QT_NETPLAY_H

#include <string>

class Config;
class consoleWin_t;

// Options in fceux.cfg, mirroring the Win32 fk* keys (drivers/win/fk_netplay.cpp).
struct FkQtNetOptions
{
	bool host;
	std::string address;
	int port;
	std::string nick;
	bool spectate, lateJoin, rollback;
	int maxPlayers;
	bool romTransfer, stateTransfer, udp, startState, spectators, sameDelay;
	int hostDelay, guestDelay;        // -1 Auto
	int encryption;                   // 0 None, 1 Data, 2 All
	bool forceEncryption;
	int ciphers, groups;              // 2 bits per entry (net::Cipher / net::Group order): 0 Allow, 1 Prefer, 2 Disallow
	std::string certificate, privateKey;
	bool certFallback;
	std::string directory;
	bool directoryTls, listGame;
	FkQtNetOptions();
};

void FkQtNetAddConfigOptions(Config *config);
// After the configuration is loaded: reads the options, installs the netglue listener, ROM
// loader and received folder, and handles the FCEUXK_NETTEST* self-test variables.
void FkQtNetLoadConfig(Config *config);
void FkQtNetSaveConfig(Config *config);
// GUI thread. Changes are written to g_config at once.
FkQtNetOptions &FkQtNetGetOptions(void);
void FkQtNetStoreOptions(void);

// FkQtBuildNetplayMenu: connects Network Play..., Waiting Games... and Encryption...
void FkQtNetInit(consoleWin_t *win);
// fceuWrapperInit: the file argument is an fceuxk:// join link (true), which FkQtNetInit opens in
// Network Play once the main window exists, instead of a ROM to load (false).
bool FkQtNetSetStartupLink(const char *argument);

// Emulator thread, emulator lock held (fceuWrapperUpdate): end requests, then FK_NetPoll.
void FkQtNetEmuPoll(void);
// Emulator thread, lock held: FK_NetInGame() and FK_NetEmulate() (netglue.h; fceuWrapper.cpp
// cannot include it after the Qt headers).
bool FkQtNetInGame(void);
bool FkQtNetEmulate(unsigned char **gfx, int **sound, int *soundSize, int skip);

// Any thread. True while a netplay session (lobby or game) is open.
bool FkQtNetActive(void);
// Asks the emulator thread to leave the session (FK_NetEnd). False if none is open. Any thread.
bool FkQtNetRequestEnd(const char *reason);
// consoleWin_t::closeApp (GUI thread): leaves a session and waits up to three seconds.
void FkQtNetShutdown(void);
// True while the emulator thread waits for a ROM load on the GUI thread.
bool FkQtNetRomLoading(void);

#endif
