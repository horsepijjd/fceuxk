// FCEUXK Qt Kaillera games over the native n02 client (see FkKaillera.h).
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Follows the Win32 backend (drivers/win/fk_kaillera.cpp) and the Snes9x++ Qt Kaillera code by
// the same author: game list from the ROM catalog, ROM loading on gameCallback, the game loop
// driven by the sync protocol, test hooks (FCEUXK_KAILLERA_TRACE, FCEUXK_KAILLERA_TEST_INPUT).

#include <QAction>
#include <QApplication>
#include <QMessageBox>
#include <QTimer>

#include "Qt/FkKaillera.h"
#include "Qt/FkKailleraDialog.h"
#include "Qt/FkCore.h"
#include "Qt/FkDialogs.h"
#include "Qt/ConsoleWindow.h"
#include "Qt/fceuWrapper.h"
#include "Qt/dface.h"
#include "common/configSys.h"

#include "../../fceu.h"
#include "../../driver.h"
#include "../../movie.h"
#include "../../fceuxk/kaillera_sync.h"
#include "../../fceuxk/session.h"
#include "../../fceuxk/chat.h"
#include "../../fceuxk/romcatalog.h"
#include "../../fceuxk/sha256.h"
#include "../../fceuxk/version.h"
#ifdef FCEUXK_NATIVE_KAILLERA
#include "../../fceuxk/kaillera/native.h"
#endif

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>

extern int currFrameCounter;

namespace
{
// ---- options (GUI thread) ----------------------------------------------------------------------
std::string nickSetting;
bool stateTransfer = true;
bool sendBattery = true;
}

void FkQtKailleraAddConfigOptions(Config *config)
{
	config->addOption("SDL.FkKailleraNickname", "");
	config->addOption("SDL.FkKailleraStateTransfer", 1);
	config->addOption("SDL.FkKailleraSendBattery", 1);
}

void FkQtKailleraLoadConfig(Config *config)
{
	int value = 1;
	config->getOption("SDL.FkKailleraNickname", &nickSetting);
	config->getOption("SDL.FkKailleraStateTransfer", &value);
	stateTransfer = value != 0;
	value = 1;
	config->getOption("SDL.FkKailleraSendBattery", &value);
	sendBattery = value != 0;
}

void FkQtKailleraSaveConfig(Config *config)
{
	config->setOption("SDL.FkKailleraNickname", nickSetting);
	config->setOption("SDL.FkKailleraStateTransfer", stateTransfer ? 1 : 0);
	config->setOption("SDL.FkKailleraSendBattery", sendBattery ? 1 : 0);
}

std::string FkQtKailleraNickname(void)
{
	if (!nickSetting.empty())
		return nickSetting;
	FCEU_WRAPPER_SCOPED_LOCK();
	return FK_KailleraNickname(std::string(QCoreApplication::applicationDirPath().toUtf8().constData()),
		FK_RomCatalogGetFolder());
}

void FkQtKailleraSetNickname(const std::string &nick)
{
	nickSetting = nick.substr(0, 31);
	if (g_config)
		g_config->setOption("SDL.FkKailleraNickname", nickSetting);
}

bool FkQtKailleraStateTransfer(void) { return stateTransfer; }
bool FkQtKailleraSendBattery(void) { return sendBattery; }

void FkQtKailleraSetStateTransfer(bool allow)
{
	stateTransfer = allow;
	if (g_config)
		g_config->setOption("SDL.FkKailleraStateTransfer", allow ? 1 : 0);
}

void FkQtKailleraSetSendBattery(bool send)
{
	sendBattery = send;
	if (g_config)
		g_config->setOption("SDL.FkKailleraSendBattery", send ? 1 : 0);
}

#ifdef FCEUXK_NATIVE_KAILLERA

namespace
{
const char kChatEntry[] = "*Chat (not game)";
const char kAwayEntry[] = "*Away (leave messages)";
const std::chrono::milliseconds kStatusInterval(200);

consoleWin_t *window = nullptr;
std::atomic<bool> gameOpen(false);
std::atomic<bool> endRequested(false);
std::mutex requestLock;
std::string requestReason;

// Emulator thread.
int waits = 0;   // consecutive synchronization ticks the client answered with 0
bool inFrame = false;
int frameCounterBefore = 0;
uint64_t frames = 0;
int lastMode = -1;
std::string shownStatus;
std::chrono::steady_clock::time_point statusTime;
FILE *traceFile = NULL;

QString Q(const std::string &s) { return QString::fromUtf8(s.data(), (int)s.size()); }

// Kaillera text is 8-bit: FCEUXK and most clients send UTF-8, the Win32 n02 window sends the ANSI
// code page. Invalid UTF-8 is read as Latin-1 (the printable part of Windows-1252).
bool ValidUtf8(const std::string &s)
{
	size_t i = 0;
	while (i < s.size())
	{
		const unsigned char c = (unsigned char)s[i];
		size_t length;
		if (c < 0x80)
			length = 1;
		else if (c >= 0xC2 && c <= 0xDF)
			length = 2;
		else if (c >= 0xE0 && c <= 0xEF)
			length = 3;
		else if (c >= 0xF0 && c <= 0xF4)
			length = 4;
		else
			return false;
		if (i + length > s.size())
			return false;
		for (size_t k = 1; k < length; k++)
		{
			if (((unsigned char)s[i + k] & 0xC0) != 0x80)
				return false;
		}
		i += length;
	}
	return true;
}

std::string KailleraTextToUtf8(const char *text)
{
	if (!text)
		return std::string();
	const std::string s(text, strnlen(text, 1024));
	if (ValidUtf8(s))
		return s;
	return std::string(QString::fromLatin1(s.data(), (int)s.size()).toUtf8().constData());
}

void PostToGui(const std::function<void()> &fn)
{
	QMetaObject::invokeMethod(qApp, fn, Qt::QueuedConnection);
}

void ShowError(const std::string &text)
{
	const QString message = Q(text);
	PostToGui([message] { QMessageBox::warning(consoleWindow, QObject::tr("Kaillera"), message); });
}

void SetTitleStatus(const std::string &status)
{
	const QString title = status.empty() ? QString(FCEUXK_TITLE) : QString(FCEUXK_TITLE " - ") + Q(status);
	PostToGui([title] {
		if (consoleWindow)
			consoleWindow->setWindowTitle(title);
		FkQtNetplayUpdateActions();
	});
}

// ---- test driver: FCEUXK_KAILLERA_AUTO ---------------------------------------------------------
// "mode=host|join|server-create|server-join;addr=127.0.0.1;port=27886;game=<title>;nick=<name>;
//  players=<n>;state=<frame>;chat=<frame>:<text>;disconnect=<frame>;closerom=<frame>;quit=<frame>;
//  quitend=<seconds>"
// opens the Kaillera dialog, connects (peer-to-peer or server), selects Ready / creates, joins
// and starts the room, then acts at the given frame of the game (frames since the game was
// synchronized): player 1 saves and loads a state, a chat line is typed into the >_ prompt,
// Netplay > Disconnect, File > Close ROM, closing the window. quitend closes FCEUXK that many seconds after the
// game ended. Immutable after FkQtKailleraInit, so the emulator thread reads it freely.
struct AutoConfig
{
	bool on;
	std::string mode, addr, game, nick, chatText;
	int port, players, speed, quitEnd;
	long stateAt, chatAt, disconnectAt, closeRomAt, quitAt;
	AutoConfig() : on(false), port(27886), players(2), speed(1), quitEnd(-1), stateAt(-1), chatAt(-1),
		disconnectAt(-1), closeRomAt(-1), quitAt(-1) {}
};
AutoConfig autoCfg;

struct AutoProgress
{
	bool dialog, connected, ready, created, joined, started, inRoom;
	AutoProgress() : dialog(false), connected(false), ready(false), created(false), joined(false), started(false), inRoom(false) {}
};
AutoProgress autoGui;              // GUI thread
bool stateDone = false, chatDone = false, disconnectDone = false, closeRomDone = false, quitDone = false;   // emulator thread

void ParseAuto(void)
{
	const char *env = getenv("FCEUXK_KAILLERA_AUTO");
	if (!env || !*env)
		return;
	const std::string spec(env);
	size_t pos = 0;
	while (pos <= spec.size())
	{
		size_t end = spec.find(';', pos);
		if (end == std::string::npos)
			end = spec.size();
		const std::string item = spec.substr(pos, end - pos);
		pos = end + 1;
		const size_t eq = item.find('=');
		if (eq == std::string::npos)
			continue;
		const std::string key = item.substr(0, eq), value = item.substr(eq + 1);
		if (key == "mode") autoCfg.mode = value;
		else if (key == "addr") autoCfg.addr = value;
		else if (key == "port") autoCfg.port = atoi(value.c_str());
		else if (key == "game") autoCfg.game = value;
		else if (key == "nick") autoCfg.nick = value;
		else if (key == "players") autoCfg.players = atoi(value.c_str());
		else if (key == "speed") autoCfg.speed = atoi(value.c_str());
		else if (key == "state") autoCfg.stateAt = atol(value.c_str());
		else if (key == "disconnect") autoCfg.disconnectAt = atol(value.c_str());
		else if (key == "closerom") autoCfg.closeRomAt = atol(value.c_str());
		else if (key == "quit") autoCfg.quitAt = atol(value.c_str());
		else if (key == "quitend") autoCfg.quitEnd = atoi(value.c_str());
		else if (key == "chat")
		{
			const size_t colon = value.find(':');
			autoCfg.chatAt = atol(value.substr(0, colon).c_str());
			autoCfg.chatText = colon == std::string::npos ? std::string("hello") : value.substr(colon + 1);
		}
	}
	autoCfg.on = !autoCfg.mode.empty() && !autoCfg.game.empty();
}

void AutoPoll(void)
{
	if (!autoGui.dialog)
	{
		FkQtOpenKailleraDialog(window);
		autoGui.dialog = true;
		return;
	}
	if (FkQtKailleraGameOpen() || (autoGui.ready && autoGui.connected) || autoGui.started || autoGui.joined)
	{
		// Test scripts wait for this line before the room owner starts the game.
		if (autoGui.joined && !autoGui.inRoom && !FkQtKailleraGameOpen() && FK_KNGetView().inRoom)
		{
			autoGui.inRoom = true;
			printf("FCEUXK_KAILLERA_AUTO: in the room\n");
			fflush(stdout);
		}
		return;   // done (and no polling of the client while the game uses it)
	}
	if (!FK_KNHasGame(autoCfg.game))
		return;   // the ROM folder scan has not filled the game list yet
	const std::string nick = autoCfg.nick.empty() ? FkQtKailleraNickname() : autoCfg.nick;
	const FK_KNView view = FK_KNGetView();
	const bool server = autoCfg.mode.compare(0, 6, "server") == 0;
	if (!autoGui.connected)
	{
		if (!autoCfg.nick.empty())
			FkQtKailleraSetNickname(nick);
		if (autoCfg.mode == "host")
			autoGui.connected = FK_KNOpenPeer(std::string(), autoCfg.port, nick, autoCfg.game);
		else if (autoCfg.mode == "join")
			autoGui.connected = FK_KNOpenPeer(autoCfg.addr, autoCfg.port, nick, std::string());
		else if (server)
			autoGui.connected = FK_KNConnect(autoCfg.addr, autoCfg.port, nick, autoCfg.speed, "FCEUXK Test Server");
		return;
	}
	if (!server)
	{
		if (view.inRoom && !view.ready && !view.playing && !autoGui.ready)
		{
			FK_KNStartGame();   // Ready
			autoGui.ready = true;
		}
		return;
	}
	if (autoCfg.mode == "server-create")
	{
		if (view.loggedIn && !view.inRoom && !autoGui.created)
			autoGui.created = FK_KNCreateRoom(autoCfg.game);
		if (view.inRoom && !autoGui.started && (int)FK_KNUsers(true).size() >= autoCfg.players)
		{
			FK_KNStartGame();
			autoGui.started = true;
		}
	}
	else if (view.loggedIn && !view.inRoom && !autoGui.joined)
	{
		const std::vector<FK_KNRoom> rooms = FK_KNRooms();
		for (size_t i = 0; i < rooms.size(); i++)
		{
			if (rooms[i].name == autoCfg.game)
			{
				autoGui.joined = FK_KNJoinRoom(rooms[i].id);
				break;
			}
		}
	}
}

// Emulator thread, before a frame of the game.
void RunScript(void)
{
	if (!autoCfg.on)
		return;
	const long f = (long)frames;
	if (autoCfg.stateAt >= 0 && f >= autoCfg.stateAt && !stateDone)
	{
		stateDone = true;
		if (FK_SessionLocalPlayer() == 1)
		{
			FCEUI_SaveState(NULL, false);
			FCEUI_LoadState(NULL, false);
		}
	}
	if (autoCfg.chatAt >= 0 && f >= autoCfg.chatAt && !chatDone)
	{
		chatDone = true;
		if (FK_ChatPromptOpen())
		{
			const QList<uint> codepoints = Q(autoCfg.chatText).toUcs4();
			for (uint cp : codepoints)
				FK_ChatPromptChar(cp);
			FK_ChatPromptEnter();
		}
	}
	if (autoCfg.disconnectAt >= 0 && f >= autoCfg.disconnectAt && !disconnectDone)
	{
		disconnectDone = true;
		PostToGui([] {
			FkQtNetplayUpdateActions();
			if (QAction *act = FkQtNetplayAction(FKQT_DISCONNECT))
				act->trigger();
		});
	}
	if (autoCfg.closeRomAt >= 0 && f >= autoCfg.closeRomAt && !closeRomDone)
	{
		closeRomDone = true;
		PostToGui([] {
			// File > Close ROM (consoleWin_t::closeROMCB)
			FCEU_WRAPPER_SCOPED_LOCK();
			CloseGame();
		});
	}
	if (autoCfg.quitAt >= 0 && f >= autoCfg.quitAt && !quitDone)
	{
		quitDone = true;
		PostToGui([] { if (consoleWindow) consoleWindow->close(); });
	}
}

// ---- tests: FCEUXK_KAILLERA_TRACE=<file> logs a RAM+battery CRC per frame (as on Win32) ------
void TraceOpen(void)
{
	const char *path = getenv("FCEUXK_KAILLERA_TRACE");
	if (path && *path)
		traceFile = fopen(path, "a");
	const char *seed = getenv("FCEUXK_KAILLERA_TEST_INPUT");
	FK_KailleraSetTestInput(seed && *seed ? (uint32_t)strtoul(seed, NULL, 10) : 0);
}

void TraceLine(const char *what, uint64_t frame)
{
	if (traceFile)
		fprintf(traceFile, "%s %llu\n", what, (unsigned long long)frame);
}

void TraceFrame(uint64_t frame)
{
	if (!traceFile || !GameInfo)
		return;
	uint32_t crc = FK_Crc32(0, RAM, 0x800);
	std::vector<uint8_t> battery;
	if (FK_SessionCaptureBattery(battery) && !battery.empty())
		crc = FK_Crc32(crc, &battery[0], battery.size());
	fprintf(traceFile, "F %llu %08x\n", (unsigned long long)frame, crc);
	if ((frame & 63) == 0)
		fflush(traceFile);
}

// ---- transport -----------------------------------------------------------------------------------
int TransportPlay(void *values, int size, void *)
{
	return FK_KNModifyPlayValues(values, size);
}

int TransportChat(const char *text, void *)
{
	return FK_KNChatSend(text);
}

void ChatCallback(char *nick, char *text)
{
	const std::string n = KailleraTextToUtf8(nick), t = KailleraTextToUtf8(text);
	FK_KailleraReceiveChat(n.c_str(), t.c_str());
}

void DropCallback(char *nick, int player)
{
	const std::string n = KailleraTextToUtf8(nick);
	FK_KailleraPlayerDropped(n.c_str(), player);
}

// ---- game start (GUI thread) ---------------------------------------------------------------------
bool FindGame(const std::string &title, FK_RomEntry *out)
{
	// The dialog gives the client the catalog titles cut to 127 bytes (the Kaillera limit).
	const std::vector<FK_RomEntry> list = FK_RomCatalogList();
	for (size_t i = 0; i < list.size(); i++)
	{
		if (list[i].title.substr(0, 127) == title)
		{
			*out = list[i];
			return true;
		}
	}
	return false;
}

bool SameAsLoaded(const FK_RomEntry &entry)
{
	FK_LoadedRom loaded;
	return GameInfo && FK_RomGetLoaded(&loaded, false) && !memcmp(loaded.entry.sha256, entry.sha256, 32);
}

void StartGame(const std::string &title, int player, int players)
{
	if (title == kChatEntry || title == kAwayEntry)
	{
		FK_KNEndGame();
		return;   // chat rooms: nothing to play
	}
	FK_RomEntry entry;
	if (!FindGame(title, &entry))
	{
		FK_KNEndGame();
		ShowError("\"" + title + "\" is not in your ROM list. Put the ROM in the ROM folder "
			"(Netplay > Automatic Movies and Chat...) and rescan.");
		return;
	}
	FK_KailleraGame g;
	g.localPlayer = player;
	g.playerCount = players;
	g.serverLabel = FK_KNServerLabel();
	g.nickname = FkQtKailleraNickname();
	g.allowStateTransfer = stateTransfer;
	g.sendBattery = sendBattery;
	std::string error;
	{
		FCEU_WRAPPER_SCOPED_LOCK();
		if (gameOpen || FK_SessionActive())
			error = "Leave the current online game first.";
		else if (!SameAsLoaded(entry))
		{
			CloseGame();
			if (!LoadGame(entry.path.c_str()) || !GameInfo || !SameAsLoaded(entry))
				error = "Could not load " + entry.path;
		}
		if (error.empty())
		{
			FK_KSyncTransport transport;
			transport.playValues = TransportPlay;
			transport.chatSend = TransportChat;
			if (FK_KailleraBegin(transport, g, &error))
			{
				endRequested = false;
				waits = 0;
				inFrame = false;
				frames = 0;
				lastMode = -1;
				shownStatus.clear();
				TraceOpen();
				gameOpen = true;
			}
		}
	}
	if (!gameOpen)
	{
		FK_KNEndGame();
		ShowError(error);
		return;
	}
	FkQtNetplayUpdateActions();
	if (consoleWindow)
	{
		consoleWindow->raise();
		consoleWindow->activateWindow();
	}
}

// n02 network thread: the GUI thread loads the game.
int GameCallback(char *game, int player, int numplayers)
{
	if (!game)
		return 0;
	const std::string title(game);
	PostToGui([title, player, numplayers] { StartGame(title, player, numplayers); });
	return 0;
}

// ---- end (emulator thread, lock held) ------------------------------------------------------------
void Finish(void)
{
	FK_KailleraEnd();
	FK_KNEndGame();   // also when the game ended locally, so the client leaves the game
	gameOpen = false;
	const std::string reason = FK_KailleraEndReason();
	FK_ChatSystem(("Kaillera: " + reason).c_str());
	FCEU_DispMessage("%s", 0, reason.c_str());
	if (traceFile)
	{
		TraceLine("E", frames);
		fclose(traceFile);
		traceFile = NULL;
	}
	FK_KailleraSetTestInput(0);
	shownStatus.clear();
	SetTitleStatus(std::string());
	if (autoCfg.on && autoCfg.quitEnd >= 0)
	{
		const int ms = autoCfg.quitEnd * 1000;
		PostToGui([ms] { QTimer::singleShot(ms, qApp, [] { if (consoleWindow) consoleWindow->close(); }); });
	}
}

void UpdateStatus(void)
{
	const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
	if (now - statusTime < kStatusInterval)
		return;
	statusTime = now;
	const std::string status = FK_KailleraStatusText();
	if (status != shownStatus)
	{
		shownStatus = status;
		SetTitleStatus(status);
	}
}
}

void FkQtKailleraInit(consoleWin_t *win)
{
	window = win;
	FK_KailleraInfos callbacks;
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.gameCallback = GameCallback;
	callbacks.chatReceivedCallback = ChatCallback;
	callbacks.clientDroppedCallback = DropCallback;
	FkQtKailleraSetCallbacks(callbacks);
	ParseAuto();
	if (autoCfg.on)
	{
		QTimer *timer = new QTimer(win);
		QObject::connect(timer, &QTimer::timeout, win, [] { AutoPoll(); });
		timer->start(100);
	}
}

int FkQtKailleraEmuStep(void)
{
	if (!gameOpen)
		return FKQT_KAILLERA_IDLE;
	if (endRequested.exchange(false))
	{
		std::string reason;
		{
			std::lock_guard<std::mutex> lock(requestLock);
			reason = requestReason;
		}
		FK_KailleraRequestEnd(reason.c_str());
	}
	FK_KailleraPoll();
	const bool frame = FK_KailleraActive() && GameInfo && FK_KailleraWantsFrame();
	if (traceFile && FK_KailleraActive())
	{
		// Mode changes: S = synchronizing (startup or savestate transfer), P = playing.
		const int mode = frame ? 1 : 0;
		if (mode != lastMode)
			TraceLine(mode ? "P" : "S", frames);
		lastMode = mode;
	}
	if (frame)
		RunScript();
	if (!FK_KailleraActive() || !GameInfo)
	{
		Finish();
		return FKQT_KAILLERA_TICK;
	}
	UpdateStatus();
	if (FK_KailleraWantsFrame())
	{
		if (FCEUI_EmulationPaused())
		{
			FCEUI_SetEmulationPaused(0);
			FCEU_DispMessage("Pause is not available in Kaillera games.", 0);
		}
		frameCounterBefore = currFrameCounter;
		inFrame = true;
		return FKQT_KAILLERA_FRAME;
	}
	waits = FK_KailleraSyncStep() == FK_KSync::STEP_WAIT ? waits + 1 : 0;
	return FKQT_KAILLERA_TICK;
}

void FkQtKailleraAfterFrame(void)
{
	if (!inFrame)
		return;
	inFrame = false;
	if (currFrameCounter != frameCounterBefore)
		TraceFrame(frames++);
}

void FkQtKailleraAfterTick(void)
{
	// The client answers 0 only while it buffers its frame delay at the start of a game (each
	// call still sends a value) and blocks otherwise, so the next tick follows at once, like
	// Snes9x++ and the Win32 port: a sleep here delays every player in the lockstep. Sleep only
	// if the client keeps answering 0, so a misbehaving one cannot spin the CPU.
	if (waits > 64)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

bool FkQtKailleraGameOpen(void)
{
	return gameOpen;
}

bool FkQtKailleraRequestEnd(const char *reason)
{
	if (!gameOpen)
		return false;
	{
		std::lock_guard<std::mutex> lock(requestLock);
		requestReason = reason ? reason : "You left the Kaillera game.";
	}
	endRequested = true;
	return true;
}

void FkQtKailleraShutdown(void)
{
	if (!FkQtKailleraRequestEnd("FCEUXK is closing."))
		return;
	for (int i = 0; i < 300 && gameOpen; i++)
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

#else // !FCEUXK_NATIVE_KAILLERA

void FkQtKailleraInit(consoleWin_t *) {}
int FkQtKailleraEmuStep(void) { return FKQT_KAILLERA_IDLE; }
void FkQtKailleraAfterFrame(void) {}
void FkQtKailleraAfterTick(void) {}
bool FkQtKailleraGameOpen(void) { return false; }
bool FkQtKailleraRequestEnd(const char *) { return false; }
void FkQtKailleraShutdown(void) {}

#endif
