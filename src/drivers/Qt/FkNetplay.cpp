// FCEUXK Qt native netplay glue (see FkNetplay.h).
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Follows the Win32 glue in drivers/win/fk_netplay.cpp.

// netglue.h first: Qt defines "slots" as a macro, and LobbyInfo has a member of that name.
#include "../../fceuxk/netglue.h"

#include <QAction>
#include <QApplication>
#include <QThread>
#include <QTimer>

#include "Qt/FkNetplay.h"
#include "Qt/FkNetplayDialog.h"
#include "Qt/FkChatWindow.h"
#include "Qt/FkCore.h"
#include "Qt/ConsoleWindow.h"
#include "Qt/fceuWrapper.h"
#include "Qt/dface.h"
#include "common/configSys.h"

#include "../../fceu.h"
#include "../../fceuxk/session.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

using namespace fceuxk::net;

#if defined(__linux__) && defined(__GLIBC__)
// Test diagnostics (FCEUXK_NETTEST, FCEUXK_NETUI_SCRIPT): SIGUSR1 writes a backtrace of every
// thread to stderr, so a test can see where a hung instance waits before it kills it.
#include <dirent.h>
#include <execinfo.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>
namespace
{
void ThreadBacktrace(int)
{
	void *frames[64];
	const int n = backtrace(frames, 64);
	char head[64];
	const int len = snprintf(head, sizeof(head), "---- thread %ld\n", (long)syscall(SYS_gettid));
	if (write(2, head, len) < 0)
		return;
	backtrace_symbols_fd(frames, n, 2);
}

void AllBacktraces(int)
{
	DIR *d = opendir("/proc/self/task");
	if (!d)
		return;
	while (struct dirent *e = readdir(d))
	{
		const long tid = atol(e->d_name);
		if (tid > 0)
			syscall(SYS_tgkill, (long)getpid(), tid, SIGUSR2);
	}
	closedir(d);
}

void InstallTestDiagnostics(void)
{
	const char *a = getenv("FCEUXK_NETTEST"), *b = getenv("FCEUXK_NETUI_SCRIPT");
	if ((a && *a) || (b && *b))
	{
		signal(SIGUSR2, ThreadBacktrace);
		signal(SIGUSR1, AllBacktraces);
	}
}
}
#else
namespace
{
void InstallTestDiagnostics(void) {}
}
#endif


FkQtNetOptions::FkQtNetOptions()
	: host(true), port(kDefaultPort), spectate(false), lateJoin(false), rollback(false), maxPlayers(2),
	  romTransfer(false), stateTransfer(true), udp(false), startState(false), spectators(true), sameDelay(true),
	  hostDelay(-1), guestDelay(-1), encryption(0), forceEncryption(false), ciphers(0), groups(0),
	  certFallback(true), directoryTls(true), listGame(false)
{
}

namespace
{
FkQtNetOptions options;   // GUI thread
std::string startupLink;  // GUI thread: an fceuxk:// link from the command line

std::atomic<bool> netActive(false);
std::atomic<bool> endRequested(false);
std::atomic<bool> romLoading(false);
std::atomic<bool> shuttingDown(false);
std::mutex requestLock;
std::string requestReason;
bool glueInstalled = false;

int Clamp(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

void PostToGui(const std::function<void()> &fn)
{
	QMetaObject::invokeMethod(qApp, fn, Qt::QueuedConnection);
}

// netglue listener: runs on the thread that holds the emulator lock (the emulator thread from
// FK_NetPoll, the GUI thread from FK_NetBegin/FK_NetStartGame). The GUI handles it later.
void Listener(FK_NetEventKind kind, const std::string &text, void *)
{
	netActive = FK_NetActive();
	FkQtNetUpdateSnapshot(true);
	const int k = (int)kind;
	PostToGui([k, text] {
		FkQtNetDialogEvent(k, text);
		FkQtNetplayUpdateActions();
	});
}

// The game a guest needs is loaded on the GUI thread like File > Open ROM. The emulator thread is
// inside FK_NetPoll here: it releases the emulator lock, so the GUI thread can take it, and waits.
struct RomJob
{
	std::mutex m;
	std::condition_variable cv;
	std::string path;
	bool done = false, ok = false, abandoned = false;
};

bool OnEmulatorThread(void)
{
	return consoleWindow && QThread::currentThread() == consoleWindow->emulatorThread;
}

bool LoadRom(const std::string &path, void *)
{
	if (!OnEmulatorThread())
		return LoadGame(path.c_str()) != 0 && GameInfo;   // GUI thread with the lock (FK_NetBegin)

	std::shared_ptr<RomJob> job = std::make_shared<RomJob>();
	job->path = path;
	romLoading = true;
	const int depth = fceuWrapperReleaseLock();
	PostToGui([job] {
		{
			std::lock_guard<std::mutex> lock(job->m);
			if (job->abandoned)
				return;
		}
		bool ok;
		{
			FCEU_WRAPPER_SCOPED_LOCK();
			ok = LoadGame(job->path.c_str()) != 0 && GameInfo;
		}
		std::lock_guard<std::mutex> lock(job->m);
		job->ok = ok;
		job->done = true;
		job->cv.notify_all();
	});
	bool ok = false;
	{
		std::unique_lock<std::mutex> lock(job->m);
		const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while (!job->done && !shuttingDown && std::chrono::steady_clock::now() < limit)
			job->cv.wait_for(lock, std::chrono::milliseconds(50));
		if (!job->done)
			job->abandoned = true;
		ok = job->done && job->ok;
	}
	fceuWrapperRestoreLock(depth);
	romLoading = false;
	return ok;
}

void InstallGlue(void)
{
	if (glueInstalled)
		return;
	glueInstalled = true;
	FK_NetSetListener(Listener, NULL);
	FK_NetSetRomLoader(LoadRom, NULL);
	FK_NetSetReceivedFolder(FkQtBaseDirectory() + "/received");
}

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
}

void FkQtNetAddConfigOptions(Config *config)
{
	const FkQtNetOptions d;
	config->addOption("SDL.FkNetHost", d.host ? 1 : 0);
	config->addOption("SDL.FkNetAddress", "");
	config->addOption("SDL.FkNetPort", d.port);
	config->addOption("SDL.FkNetNick", "");
	config->addOption("SDL.FkNetSpectate", 0);
	config->addOption("SDL.FkNetLateJoin", 0);
	config->addOption("SDL.FkNetRollback", 0);
	config->addOption("SDL.FkNetMaxPlayers", d.maxPlayers);
	config->addOption("SDL.FkNetRomTransfer", 0);
	config->addOption("SDL.FkNetStateTransfer", 1);
	config->addOption("SDL.FkNetUdp", 0);
	config->addOption("SDL.FkNetStartState", 0);
	config->addOption("SDL.FkNetSpectators", 1);
	config->addOption("SDL.FkNetSameDelay", 1);
	config->addOption("SDL.FkNetHostDelay", -1);
	config->addOption("SDL.FkNetGuestDelay", -1);
	config->addOption("SDL.FkNetEncryption", 0);
	config->addOption("SDL.FkNetForceEncryption", 0);
	config->addOption("SDL.FkNetCiphers", 0);
	config->addOption("SDL.FkNetGroups", 0);
	config->addOption("SDL.FkNetCertificate", "");
	config->addOption("SDL.FkNetPrivateKey", "");
	config->addOption("SDL.FkNetCertFallback", 1);
	config->addOption("SDL.FkNetDirectory", "");
	config->addOption("SDL.FkNetDirectoryTls", 1);
	config->addOption("SDL.FkNetListGame", 0);
}

void FkQtNetLoadConfig(Config *config)
{
	InstallTestDiagnostics();
	FkQtNetOptions &o = options;
	o.host = ConfigInt(config, "SDL.FkNetHost", 1) != 0;
	o.address = ConfigString(config, "SDL.FkNetAddress");
	o.port = Clamp(ConfigInt(config, "SDL.FkNetPort", kDefaultPort), 1024, 65535);
	o.nick = ConfigString(config, "SDL.FkNetNick");
	o.spectate = ConfigInt(config, "SDL.FkNetSpectate", 0) != 0;
	o.lateJoin = ConfigInt(config, "SDL.FkNetLateJoin", 0) != 0;
	o.rollback = ConfigInt(config, "SDL.FkNetRollback", 0) != 0;
	o.maxPlayers = Clamp(ConfigInt(config, "SDL.FkNetMaxPlayers", 2), 2, kMaxPlayers);
	o.romTransfer = ConfigInt(config, "SDL.FkNetRomTransfer", 0) != 0;
	o.stateTransfer = ConfigInt(config, "SDL.FkNetStateTransfer", 1) != 0;
	o.udp = ConfigInt(config, "SDL.FkNetUdp", 0) != 0;
	o.startState = ConfigInt(config, "SDL.FkNetStartState", 0) != 0;
	o.spectators = ConfigInt(config, "SDL.FkNetSpectators", 1) != 0;
	o.sameDelay = ConfigInt(config, "SDL.FkNetSameDelay", 1) != 0;
	o.hostDelay = Clamp(ConfigInt(config, "SDL.FkNetHostDelay", -1), -1, kMaxDelay);
	o.guestDelay = Clamp(ConfigInt(config, "SDL.FkNetGuestDelay", -1), -1, kMaxDelay);
	o.encryption = Clamp(ConfigInt(config, "SDL.FkNetEncryption", 0), 0, 2);
	o.forceEncryption = ConfigInt(config, "SDL.FkNetForceEncryption", 0) != 0;
	o.ciphers = ConfigInt(config, "SDL.FkNetCiphers", 0);
	o.groups = ConfigInt(config, "SDL.FkNetGroups", 0);
	o.certificate = ConfigString(config, "SDL.FkNetCertificate");
	o.privateKey = ConfigString(config, "SDL.FkNetPrivateKey");
	o.certFallback = ConfigInt(config, "SDL.FkNetCertFallback", 1) != 0;
	o.directory = ConfigString(config, "SDL.FkNetDirectory");
	o.directoryTls = ConfigInt(config, "SDL.FkNetDirectoryTls", 1) != 0;
	o.listGame = ConfigInt(config, "SDL.FkNetListGame", 0) != 0;
	if (o.nick.size() > (size_t)kNickLimit)
		o.nick.resize(kNickLimit);

	FCEU_WRAPPER_SCOPED_LOCK();
	if (!o.nick.empty() && FK_GetNetplayNickname().empty())
		FK_SetNetplayNickname(o.nick.c_str());
	InstallGlue();
	// Automated tests: FCEUXK_NETTEST=<log file> hosts or joins on startup (netglue.cpp).
	FK_NetTestRequestFromEnvironment();
}

void FkQtNetSaveConfig(Config *config)
{
	const FkQtNetOptions &o = options;
	config->setOption("SDL.FkNetHost", o.host ? 1 : 0);
	config->setOption("SDL.FkNetAddress", o.address);
	config->setOption("SDL.FkNetPort", o.port);
	config->setOption("SDL.FkNetNick", o.nick);
	config->setOption("SDL.FkNetSpectate", o.spectate ? 1 : 0);
	config->setOption("SDL.FkNetLateJoin", o.lateJoin ? 1 : 0);
	config->setOption("SDL.FkNetRollback", o.rollback ? 1 : 0);
	config->setOption("SDL.FkNetMaxPlayers", o.maxPlayers);
	config->setOption("SDL.FkNetRomTransfer", o.romTransfer ? 1 : 0);
	config->setOption("SDL.FkNetStateTransfer", o.stateTransfer ? 1 : 0);
	config->setOption("SDL.FkNetUdp", o.udp ? 1 : 0);
	config->setOption("SDL.FkNetStartState", o.startState ? 1 : 0);
	config->setOption("SDL.FkNetSpectators", o.spectators ? 1 : 0);
	config->setOption("SDL.FkNetSameDelay", o.sameDelay ? 1 : 0);
	config->setOption("SDL.FkNetHostDelay", o.hostDelay);
	config->setOption("SDL.FkNetGuestDelay", o.guestDelay);
	config->setOption("SDL.FkNetEncryption", o.encryption);
	config->setOption("SDL.FkNetForceEncryption", o.forceEncryption ? 1 : 0);
	config->setOption("SDL.FkNetCiphers", o.ciphers);
	config->setOption("SDL.FkNetGroups", o.groups);
	config->setOption("SDL.FkNetCertificate", o.certificate);
	config->setOption("SDL.FkNetPrivateKey", o.privateKey);
	config->setOption("SDL.FkNetCertFallback", o.certFallback ? 1 : 0);
	config->setOption("SDL.FkNetDirectory", o.directory);
	config->setOption("SDL.FkNetDirectoryTls", o.directoryTls ? 1 : 0);
	config->setOption("SDL.FkNetListGame", o.listGame ? 1 : 0);
}

FkQtNetOptions &FkQtNetGetOptions(void)
{
	return options;
}

void FkQtNetStoreOptions(void)
{
	if (g_config)
		FkQtNetSaveConfig(g_config);
}

void FkQtNetInit(consoleWin_t *win)
{
	if (QAction *act = FkQtNetplayAction(FKQT_NETWORK_PLAY))
	{
		QObject::connect(act, &QAction::triggered, win, [win] { FkQtOpenNetplayDialog(win); });
		act->setEnabled(true);
	}
	if (QAction *act = FkQtNetplayAction(FKQT_WAITING_GAMES))
	{
		QObject::connect(act, &QAction::triggered, win, [win] { FkQtOpenWaitingGamesDialog(win); });
		act->setEnabled(true);
	}
	if (QAction *act = FkQtNetplayAction(FKQT_ENCRYPTION))
	{
		QObject::connect(act, &QAction::triggered, win, [win] { FkQtOpenNetplayEncryptionDialog(win); });
		act->setEnabled(true);
	}
	FkQtNetUiTestInit(win);
	if (!startupLink.empty())
	{
		const std::string link = startupLink;
		startupLink.clear();
		QTimer::singleShot(0, win, [win, link] { FkQtOpenNetplayLink(win, link); });
	}
}

bool FkQtNetSetStartupLink(const char *argument)
{
	if (!IsJoinLink(argument))
		return false;
	startupLink = argument;
	return true;
}

void FkQtNetEmuPoll(void)
{
	if (endRequested.exchange(false))
	{
		std::string reason;
		{
			std::lock_guard<std::mutex> lock(requestLock);
			reason = requestReason;
		}
		FK_NetEnd(reason.c_str());
	}
	FK_NetPoll();
	netActive = FK_NetActive();
	FkQtNetUpdateSnapshot(false);
	FkQtChatWindowEmuPoll();
}

bool FkQtNetInGame(void)
{
	return FK_NetInGame();
}

bool FkQtNetEmulate(unsigned char **gfx, int **sound, int *soundSize, int skip)
{
	uint8_t *g = NULL;
	int32_t *s = NULL;
	int32_t n = 0;
	const bool presented = FK_NetEmulate(&g, &s, &n, skip);
	*gfx = g;
	*sound = s;
	*soundSize = n;
	return presented;
}

bool FkQtNetActive(void)
{
	return netActive;
}

bool FkQtNetRequestEnd(const char *reason)
{
	if (!netActive)
		return false;
	{
		std::lock_guard<std::mutex> lock(requestLock);
		requestReason = reason && *reason ? reason : "You left the session.";
	}
	endRequested = true;
	return true;
}

void FkQtNetShutdown(void)
{
	shuttingDown = true;
	if (!FkQtNetRequestEnd("FCEUXK is closing."))
		return;
	for (int i = 0; i < 300 && netActive; i++)
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

bool FkQtNetRomLoading(void)
{
	return romLoading;
}
