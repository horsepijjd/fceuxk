// FCEUXK Qt glue for the portable core (src/fceuxk): fceux.cfg options (SDL.Fk*), chat hotkey
// and chat prompt keyboard routing, the Netplay menu and online-session setting guards.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).

#ifndef FK_QT_CORE_H
#define FK_QT_CORE_H

#include <string>

class Config;
class QMenu;
class QAction;
class consoleWin_t;

// config.cpp InitConfig: adds the SDL.Fk* options with their defaults.
void FkQtAddConfigOptions(Config *config);
// fceuWrapperInit, after the configuration is parsed: applies the options to the core, sets the
// ROM catalog folder and cache file, installs the config save hooks and handles FCEUXK_SELFTEST.
void FkQtAfterConfigLoad(Config *config);

// consoleWin_t::initHotKeys: connects the chat hotkey (HK_FK_CHAT) and installs the keyboard
// filter that sends typed text to the chat prompt while it is open.
void FkQtInitHotKeys(consoleWin_t *win);
// consoleWin_t::createMainMenu: fills the Netplay menu.
void FkQtBuildNetplayMenu(consoleWin_t *win, QMenu *menu);
// Hardcore (RetroAchievements) mode changed: online play is unavailable while it is active.
void FkQtOnHardcoreChanged(bool active);

// Netplay menu items. Items owned by later streams start disabled; they enable and connect them.
enum FkQtNetplayItem
{
	FKQT_NETWORK_PLAY = 0,
	FKQT_WAITING_GAMES,
	FKQT_ENCRYPTION,
	FKQT_KAILLERA,
	FKQT_DISCONNECT,
	FKQT_SEND_CHAT,
	FKQT_MATTERBRIDGE,
	FKQT_AUTO_MOVIES,
	FKQT_NETPLAY_ITEM_COUNT
};
QAction *FkQtNetplayAction(FkQtNetplayItem item);
// Netplay > Disconnect: ends the running Kaillera game (FkKaillera.h). Native netplay adds its
// own session to both functions when it is integrated. GUI thread.
void FkQtNetplayDisconnect(void);
// Enables Netplay > Disconnect while an online game runs (called when the menu opens and when a
// game starts or ends).
void FkQtNetplayUpdateActions(void);

// True while the chat prompt takes the keyboard (hotkeys and game keys are suppressed).
bool FkQtChatPromptActive(void);
// Opens the chat prompt (Netplay > Send Chat). Takes the emulator lock.
void FkQtOpenChatPrompt(void);

// ROM folder option (SDL.FkRomFolder); "" means the default folder.
std::string FkQtRomFolderSetting(void);
void FkQtSetRomFolderSetting(const std::string &folder);
// Default ROM folder: $FCEUX_ROM_PATH, else "roms" in the storage directory.
std::string FkQtDefaultRomFolder(void);
// Storage directory (fceux.cfg folder), UTF-8.
std::string FkQtBaseDirectory(void);

// Online-session guard for the menu handlers: true if the RAM initialization option may change;
// otherwise the menu check marks are restored. Shows the core's message when refused.
bool FkQtRamInitChangeAllowed(QAction *const items[4], int requested);

// Sets a checkable widget or action / a spin box without emitting signals (for refused changes).
template <class W> void FkQtSetChecked(W *w, bool on)
{
	if (!w)
		return;
	const bool old = w->blockSignals(true);
	w->setChecked(on);
	w->blockSignals(old);
}
template <class W> void FkQtSetValue(W *w, int value)
{
	if (!w)
		return;
	const bool old = w->blockSignals(true);
	w->setValue(value);
	w->blockSignals(old);
}

#endif
