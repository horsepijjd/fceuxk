// FCEUXK Qt glue for the portable core: fceux.cfg options, chat hotkey and prompt keyboard
// routing, Netplay menu, online-session setting guards.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// The prompt key handling follows the Snes9x++ chat input (same author).
//
// Threading: the core runs on the emulator thread. Everything here runs on the GUI thread and
// takes the emulator lock (FCEU_WRAPPER_*) before calling into the core.

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QKeyEvent>
#include <QMenu>
#include <QShortcut>
#include <QWidget>

#include "Qt/FkCore.h"
#include "Qt/FkChatWindow.h"
#include "Qt/FkDialogs.h"
#include "Qt/FkKaillera.h"
#include "Qt/FkNetplay.h"
#include "Qt/ConsoleWindow.h"
#include "Qt/config.h"
#include "Qt/fceuWrapper.h"
#include "Qt/input.h"
#include "common/configSys.h"

#include "../../driver.h"
#include "../../fceuxk/session.h"
#include "../../fceuxk/chat.h"
#include "../../fceuxk/automovie.h"
#include "../../fceuxk/matterbridge.h"
#include "../../fceuxk/romcatalog.h"
#include "../../fceuxk/selftest.h"

#include <stdlib.h>

extern int RAMInitOption;

namespace
{
QAction *netplayActions[FKQT_NETPLAY_ITEM_COUNT] = {};
std::string romFolderSetting;
int swallowKey = 0;   // Qt::Key of the chat hotkey: its auto-repeats must not reach the prompt

std::string ConfigString(Config *config, const char *name)
{
	std::string value;
	config->getOption(name, &value);
	return value;
}

int ConfigInt(Config *config, const char *name, int fallback)
{
	int value = fallback;
	config->getOption(name, &value);
	return value;
}

void ApplyRomFolder(void)
{
	FK_RomCatalogSetFolder(romFolderSetting.empty() ? FkQtDefaultRomFolder() : romFolderSetting);
	FK_RomCatalogSetCacheFile(FkQtBaseDirectory() + "/rom-list.cache");
}

// Config::save hooks. The core values are written into g_config, and while the file is written
// the user's own emulation settings are put back into the globals (the Qt config only stores
// values set from the GUI, but the swap keeps the rule of the core: no session values on disk).
bool saveLocked = false;

void BeforeConfigSave(Config *config)
{
	saveLocked = FCEU_WRAPPER_TRYLOCK(1000);
	config->setOption("SDL.FkAutoMovieOffline", FK_AutoMovieGetEnabled(FK_AUTOMOVIE_OFFLINE) ? 1 : 0);
	config->setOption("SDL.FkAutoMovieNative", FK_AutoMovieGetEnabled(FK_AUTOMOVIE_NATIVE) ? 1 : 0);
	config->setOption("SDL.FkAutoMovieKaillera", FK_AutoMovieGetEnabled(FK_AUTOMOVIE_KAILLERA) ? 1 : 0);
	config->setOption("SDL.FkAutoMovieDir", FK_AutoMovieGetDirectory());
	config->setOption("SDL.FkRecordChat", FK_ChatGetRecordToMovie() ? 1 : 0);
	config->setOption("SDL.FkShowChat", FK_ChatGetShowOnScreen() ? 1 : 0);
	config->setOption("SDL.FkChatWindow", FK_ChatGetAutoOpenWindow() ? 1 : 0);
	const FK_MatterbridgeConfig mb = FK_MatterbridgeGetConfig();
	config->setOption("SDL.FkMatterbridgeUrl", mb.url);
	config->setOption("SDL.FkMatterbridgeGateway", mb.gateway);
	// The token is kept in memory only, so a bridge that needs one is not enabled at startup.
	config->setOption("SDL.FkMatterbridgeEnabled", (FK_MatterbridgeIsEnabledByUser() && mb.token.empty()) ? 1 : 0);
	config->setOption("SDL.FkRomFolder", romFolderSetting);
	config->setOption("SDL.FkNetplayNickname", FK_GetNetplayNickname());
	FkQtKailleraSaveConfig(config);
	FkQtNetSaveConfig(config);
	if (saveLocked)
		FK_SettingsBeginConfigSave();
}

void AfterConfigSave(Config *)
{
	if (saveLocked)
	{
		FK_SettingsEndConfigSave();
		FCEU_WRAPPER_UNLOCK();
		saveLocked = false;
	}
}

// Sends keyboard input of the console window to the chat prompt while it is open. Shortcut
// overrides are accepted so no QShortcut (hotkeys, menu accelerators) fires; key presses go to
// the prompt instead of the game; releases still reach the console so held keys are released.
class ChatKeyFilter : public QObject
{
public:
	explicit ChatKeyFilter(QObject *parent) : QObject(parent) {}

protected:
	bool eventFilter(QObject *watched, QEvent *event) override
	{
		const QEvent::Type type = event->type();
		if (type != QEvent::KeyPress && type != QEvent::KeyRelease && type != QEvent::ShortcutOverride)
			return QObject::eventFilter(watched, event);
		if (!FK_ChatPromptActive())
		{
			swallowKey = 0;
			return QObject::eventFilter(watched, event);
		}
		QWidget *widget = qobject_cast<QWidget *>(watched);
		if (!widget || !consoleWindow || widget->window() != consoleWindow)
			return QObject::eventFilter(watched, event);

		QKeyEvent *key = static_cast<QKeyEvent *>(event);
		if (type == QEvent::ShortcutOverride)
		{
			key->accept();
			return true;
		}
		if (type == QEvent::KeyRelease)
		{
			if (swallowKey && key->key() == swallowKey && !key->isAutoRepeat())
				swallowKey = 0;
			return false;
		}
		if (swallowKey && key->key() == swallowKey)
			return true;   // the chat hotkey itself, held or auto-repeating
		swallowKey = 0;

		FCEU_WRAPPER_SCOPED_LOCK();
		switch (key->key())
		{
		case Qt::Key_Return:
		case Qt::Key_Enter:
			FK_ChatPromptEnter();
			break;
		case Qt::Key_Escape:
			FK_ChatPromptEscape();
			break;
		case Qt::Key_Backspace:
			FK_ChatPromptBackspace();
			break;
		case Qt::Key_Delete:
			FK_ChatPromptClear();
			break;
		default:
		{
			const QList<uint> codepoints = key->text().toUcs4();
			for (uint cp : codepoints)
			{
				if (cp >= 0x20 && cp != 0x7F)
					FK_ChatPromptChar(cp);
			}
			break;
		}
		}
		return true;
	}
};

ChatKeyFilter *keyFilter = nullptr;

void ChatHotkeyActivated(void)
{
	FCEU_WRAPPER_SCOPED_LOCK();
	if (FK_ChatPromptActive())
		return;
	swallowKey = Hotkeys[HK_FK_CHAT].qkey.value;
	FK_ChatHotkey();
	if (!FK_ChatPromptActive())
		swallowKey = 0;
}

QAction *AddAction(QMenu *menu, consoleWin_t *win, FkQtNetplayItem item, const QString &text, const QString &tip)
{
	QAction *act = new QAction(text, win);
	act->setStatusTip(tip);
	act->setToolTip(tip);
	menu->addAction(act);
	netplayActions[item] = act;
	return act;
}
}

void FkQtAddConfigOptions(Config *config)
{
	config->addOption("SDL.FkAutoMovieOffline", 0);
	config->addOption("SDL.FkAutoMovieNative", 1);
	config->addOption("SDL.FkAutoMovieKaillera", 1);
	config->addOption("SDL.FkAutoMovieDir", "");
	config->addOption("SDL.FkRecordChat", 1);
	config->addOption("SDL.FkShowChat", 1);
	config->addOption("SDL.FkChatWindow", 1);
	config->addOption("SDL.FkMatterbridgeEnabled", 0);
	config->addOption("SDL.FkMatterbridgeUrl", FK_MatterbridgeConfig().url);
	config->addOption("SDL.FkMatterbridgeGateway", "");
	config->addOption("SDL.FkRomFolder", "");
	config->addOption("SDL.FkNetplayNickname", "");
	FkQtKailleraAddConfigOptions(config);
	FkQtNetAddConfigOptions(config);
}

void FkQtAfterConfigLoad(Config *config)
{
	FCEU_WRAPPER_SCOPED_LOCK();
	FK_AutoMovieSetEnabled(FK_AUTOMOVIE_OFFLINE, ConfigInt(config, "SDL.FkAutoMovieOffline", 0) != 0);
	FK_AutoMovieSetEnabled(FK_AUTOMOVIE_NATIVE, ConfigInt(config, "SDL.FkAutoMovieNative", 1) != 0);
	FK_AutoMovieSetEnabled(FK_AUTOMOVIE_KAILLERA, ConfigInt(config, "SDL.FkAutoMovieKaillera", 1) != 0);
	FK_AutoMovieSetDirectory(ConfigString(config, "SDL.FkAutoMovieDir"));
	FK_ChatSetRecordToMovie(ConfigInt(config, "SDL.FkRecordChat", 1) != 0);
	FK_ChatSetShowOnScreen(ConfigInt(config, "SDL.FkShowChat", 1) != 0);
	FK_ChatSetAutoOpenWindow(ConfigInt(config, "SDL.FkChatWindow", 1) != 0);

	FK_MatterbridgeConfig mb;
	const std::string url = ConfigString(config, "SDL.FkMatterbridgeUrl");
	if (!url.empty())
		mb.url = url;
	mb.gateway = ConfigString(config, "SDL.FkMatterbridgeGateway");
	if (!FK_MatterbridgeSetup(mb, ConfigInt(config, "SDL.FkMatterbridgeEnabled", 0) != 0))
		FK_MatterbridgeSetup(mb, false);

	std::string nick = ConfigString(config, "SDL.FkNetplayNickname");
	if (nick.empty())
		nick = ConfigString(config, "SDL.NetworkUsername");
	FK_SetNetplayNickname(nick.c_str());
	FkQtKailleraLoadConfig(config);
	FkQtNetLoadConfig(config);

	romFolderSetting = ConfigString(config, "SDL.FkRomFolder");
	ApplyRomFolder();

	Config::setSaveHooks(BeforeConfigSave, AfterConfigSave);

	// Automated tests: FCEUXK_SELFTEST=<log file> runs the core self-test on the first frame.
	const char *log = getenv("FCEUXK_SELFTEST");
	if (log && *log)
		FK_SelfTestRequest(log);
}

void FkQtInitHotKeys(consoleWin_t *win)
{
	QShortcut *shortcut = Hotkeys[HK_FK_CHAT].getShortcut();
	if (shortcut)
		QObject::connect(shortcut, &QShortcut::activated, win, [] { ChatHotkeyActivated(); });
	if (!keyFilter)
	{
		keyFilter = new ChatKeyFilter(qApp);
		qApp->installEventFilter(keyFilter);
	}
}

void FkQtBuildNetplayMenu(consoleWin_t *win, QMenu *menu)
{
	QObject::connect(menu, SIGNAL(aboutToShow(void)), win, SLOT(mainMenuOpen(void)));
	QObject::connect(menu, SIGNAL(aboutToHide(void)), win, SLOT(mainMenuClose(void)));

	// Native netplay (FkNetplay.cpp enables and connects these three) and Kaillera.
	AddAction(menu, win, FKQT_NETWORK_PLAY, QObject::tr("&Network Play..."),
		QObject::tr("Host or join an FCEUXK netplay game."))->setEnabled(false);
	AddAction(menu, win, FKQT_WAITING_GAMES, QObject::tr("&Waiting Games..."),
		QObject::tr("Browse games waiting for players on ZBattle II."))->setEnabled(false);
	AddAction(menu, win, FKQT_ENCRYPTION, QObject::tr("&Encryption..."),
		QObject::tr("Netplay encryption and TLS settings."))->setEnabled(false);
	QAction *kaillera = AddAction(menu, win, FKQT_KAILLERA, QObject::tr("&Kaillera..."),
		QObject::tr("Open the Kaillera client (servers, lobby, game room, peer-to-peer)."));
	QObject::connect(kaillera, &QAction::triggered, win, [win] { FkQtOpenKailleraDialog(win); });
	kaillera->setEnabled(FkQtKailleraAvailable());
	QAction *disconnect = AddAction(menu, win, FKQT_DISCONNECT, QObject::tr("&Disconnect"),
		QObject::tr("Leave the current online game."));
	disconnect->setEnabled(false);
	QObject::connect(disconnect, &QAction::triggered, win, [] { FkQtNetplayDisconnect(); });
	QObject::connect(menu, &QMenu::aboutToShow, win, [] { FkQtNetplayUpdateActions(); });
	menu->addSeparator();

	QAction *chat = AddAction(menu, win, FKQT_SEND_CHAT, QObject::tr("Send &Chat"),
		QObject::tr("Type a chat message on the game screen (Enter sends, Esc cancels)."));
	QObject::connect(chat, &QAction::triggered, win, [] { FkQtOpenChatPrompt(); });
	QAction *chatWindow = AddAction(menu, win, FKQT_CHAT_WINDOW, QObject::tr("C&hat Window..."),
		QObject::tr("Chat transcript and input in a separate window (lobby, game, Matterbridge, movies)."));
	QObject::connect(chatWindow, &QAction::triggered, win, [win] { FkQtOpenChatWindow(win, true); });
	QAction *mb = AddAction(menu, win, FKQT_MATTERBRIDGE, QObject::tr("&Matterbridge..."),
		QObject::tr("Relay chat through a Matterbridge API gateway."));
	QObject::connect(mb, &QAction::triggered, win, [win] { FkQtOpenMatterbridgeDialog(win); });
	QAction *movies = AddAction(menu, win, FKQT_AUTO_MOVIES, QObject::tr("&Automatic Movies and Chat..."),
		QObject::tr("Automatic movie recording, chat recording and display, ROM folder."));
	QObject::connect(movies, &QAction::triggered, win, [win] { FkQtOpenAutoMoviesDialog(win); });

	FkQtKailleraInit(win);
	FkQtNetInit(win);
	FkQtChatWindowInit(win);
}

void FkQtNetplayDisconnect(void)
{
	if (FkQtKailleraRequestEnd("You left the Kaillera game."))
		return;
	FkQtNetRequestEnd("You left the session.");
}

void FkQtNetplayUpdateActions(void)
{
	if (netplayActions[FKQT_DISCONNECT])
		netplayActions[FKQT_DISCONNECT]->setEnabled(FkQtKailleraGameOpen() || FkQtNetActive());
}

void FkQtOnHardcoreChanged(bool active)
{
	if (netplayActions[FKQT_KAILLERA])
		netplayActions[FKQT_KAILLERA]->setEnabled(!active && FkQtKailleraAvailable());
	if (netplayActions[FKQT_NETWORK_PLAY])
		netplayActions[FKQT_NETWORK_PLAY]->setEnabled(!active);
	if (netplayActions[FKQT_WAITING_GAMES])
		netplayActions[FKQT_WAITING_GAMES]->setEnabled(!active);
}

QAction *FkQtNetplayAction(FkQtNetplayItem item)
{
	return (item >= 0 && item < FKQT_NETPLAY_ITEM_COUNT) ? netplayActions[item] : nullptr;
}

bool FkQtChatPromptActive(void)
{
	return FK_ChatPromptActive();
}

void FkQtOpenChatPrompt(void)
{
	FCEU_WRAPPER_SCOPED_LOCK();
	swallowKey = 0;
	FK_ChatPromptOpen();
	if (consoleWindow)
		consoleWindow->activateWindow();
}

std::string FkQtRomFolderSetting(void)
{
	return romFolderSetting;
}

void FkQtSetRomFolderSetting(const std::string &folder)
{
	romFolderSetting = folder;
	ApplyRomFolder();
	if (g_config)
		g_config->setOption("SDL.FkRomFolder", romFolderSetting);
}

std::string FkQtBaseDirectory(void)
{
	const char *base = FCEUI_GetBaseDirectory();
	return base ? std::string(base) : std::string(".");
}

std::string FkQtDefaultRomFolder(void)
{
	const char *env = getenv("FCEUX_ROM_PATH");
	if (env && *env)
		return env;
	return FkQtBaseDirectory() + "/roms";
}

bool FkQtRamInitChangeAllowed(QAction *const items[4], int requested)
{
	if (requested == RAMInitOption || FK_SettingsChangeAllowed())
		return true;
	for (int i = 0; i < 4; i++)
		FkQtSetChecked(items[i], i == RAMInitOption);
	return false;
}
