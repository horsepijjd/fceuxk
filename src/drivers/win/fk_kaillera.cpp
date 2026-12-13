// FCEUXK Win32 Kaillera: kailleraclient.dll (n02) backend for the shared Kaillera protocol.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from the Snes9x++ Win32 Kaillera code by the same author (DLL loading, game list,
// running the game inside the client's gameCallback).
//
// kailleraSelectServerDialog() runs its own message loop and calls gameCallback when a game
// starts. The game runs inside that callback: this file has its own copy of FCEUX's main loop
// (FCEUI_Emulate + FCEUD_Update, which throttles, plays sound and pumps window messages), so the
// window stays responsive. Synchronization ticks (startup, savestate transfers) run without
// emulation or throttling. The callback returns when the game ends: kailleraEndGame from the
// client (modifyPlayValues fails), Netplay > Disconnect, closing the ROM, a protocol error, or
// exiting FCEUXK (the exit waits until the client window is closed).

#include "common.h"
#include "main.h"
#include "fk_kaillera.h"
#include "fk_kaillera_res.h"
#include "fceuxk_resource.h"
#include "../../fceu.h"
#include "../../driver.h"
#include "../../fceuxk/kaillera_sync.h"
#include "../../fceuxk/session.h"
#include "../../fceuxk/chat.h"
#include "../../fceuxk/romcatalog.h"
#include "../../fceuxk/sha256.h"
#include "../../fceuxk/fsutil.h"
#include "../../fceuxk/version.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>

void UpdateFCEUWindow(void);                       // window.cpp
void SetMainWindowText(void);                      // window.cpp
void FCEUD_Update(uint8 *XBuf, int32 *Buffer, int Count);   // main.cpp
extern bool closeGame;                             // main.cpp

// ---- Kaillera client API (layout of the Kaillera SDK's kailleraInfos) -------------------------
namespace
{
struct KailleraInfos
{
	char *appName;
	char *gameList;
	int (WINAPI *gameCallback)(char *game, int player, int numplayers);
	void (WINAPI *chatReceivedCallback)(char *nick, char *text);
	void (WINAPI *clientDroppedCallback)(char *nick, int playernb);
	void (WINAPI *moreInfosCallback)(char *gamename);
};

struct KailleraApi
{
	HMODULE dll;
	int (WINAPI *getVersion)(char *version);
	int (WINAPI *init)(void);
	int (WINAPI *shutdown)(void);
	int (WINAPI *setInfos)(KailleraInfos *infos);
	int (WINAPI *selectServerDialog)(HWND parent);
	int (WINAPI *modifyPlayValues)(void *values, int size);
	int (WINAPI *chatSend)(char *text);
	int (WINAPI *endGame)(void);
};

const char kChatEntry[] = "*Chat (not game)";
const char kAwayEntry[] = "*Away (leave messages)";

KailleraApi api;
KailleraInfos infos;
char appName[] = FCEUXK_KAILLERA_APP_NAME;
std::vector<char> gameList;
std::map<std::string, FK_RomEntry> games;   // title as given to the client (ANSI) -> ROM
bool clientOpen = false;
bool inGame = false;
bool exitDeferred = false;
std::string kailleraVersion;
FILE *traceFile = NULL;                      // FCEUXK_KAILLERA_TRACE (tests)
}

int fkKailleraStateTransfer = 1;
int fkKailleraSendBattery = 1;

CFGSTRUCT fkKailleraConfig[] = {
	AC(fkKailleraStateTransfer),
	AC(fkKailleraSendBattery),
	ENDCFGSTRUCT
};

// ---- text helpers ------------------------------------------------------------------------------
static std::string Convert(const std::string &s, UINT from, UINT to)
{
	if (s.empty())
		return s;
	int n = MultiByteToWideChar(from, 0, s.data(), (int)s.size(), NULL, 0);
	if (n <= 0)
		return std::string();
	std::wstring w(n, L'\0');
	MultiByteToWideChar(from, 0, s.data(), (int)s.size(), &w[0], n);
	int m = WideCharToMultiByte(to, 0, w.data(), (int)w.size(), NULL, 0, NULL, NULL);
	if (m <= 0)
		return std::string();
	std::string out(m, '\0');
	WideCharToMultiByte(to, 0, w.data(), (int)w.size(), &out[0], m, NULL, NULL);
	return out;
}

static std::string AcpToUtf8(const std::string &s) { return Convert(s, CP_ACP, CP_UTF8); }
static std::string Utf8ToAcp(const std::string &s) { return Convert(s, CP_UTF8, CP_ACP); }

// Kaillera text is 8-bit: other FCEUXK builds may send UTF-8, the n02 window sends the ANSI code page.
static std::string KailleraTextToUtf8(const char *text)
{
	if (!text)
		return std::string();
	std::string s(text, strnlen(text, 1024));
	bool ascii = true;
	for (size_t i = 0; i < s.size(); i++)
	{
		if ((unsigned char)s[i] >= 0x80)
			ascii = false;
	}
	if (ascii)
		return s;
	if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), NULL, 0) > 0)
		return s;
	return AcpToUtf8(s);
}

static std::string ExeDir(void)
{
	return AcpToUtf8(BaseDirectory);
}

// ---- DLL ---------------------------------------------------------------------------------------
static FARPROC Resolve(const char *name, int argBytes)
{
	FARPROC p = GetProcAddress(api.dll, name);
	if (!p)
	{
		// x86 __stdcall exports are decorated: _kailleraInit@0.
		char decorated[64];
		snprintf(decorated, sizeof(decorated), "_%s@%d", name, argBytes);
		p = GetProcAddress(api.dll, decorated);
	}
	return p;
}

static bool LoadApi(std::string *error)
{
	if (api.dll)
		return true;
	const std::string path = BaseDirectory + "\\kailleraclient.dll";
	memset(&api, 0, sizeof(api));
	api.dll = LoadLibraryA(path.c_str());
	if (!api.dll)
	{
		*error = "Could not load kailleraclient.dll from the FCEUXK folder:\n" + path;
		return false;
	}
	api.getVersion = (int (WINAPI *)(char *))Resolve("kailleraGetVersion", 4);
	api.init = (int (WINAPI *)(void))Resolve("kailleraInit", 0);
	api.shutdown = (int (WINAPI *)(void))Resolve("kailleraShutdown", 0);
	api.setInfos = (int (WINAPI *)(KailleraInfos *))Resolve("kailleraSetInfos", 4);
	api.selectServerDialog = (int (WINAPI *)(HWND))Resolve("kailleraSelectServerDialog", 4);
	api.modifyPlayValues = (int (WINAPI *)(void *, int))Resolve("kailleraModifyPlayValues", 8);
	api.chatSend = (int (WINAPI *)(char *))Resolve("kailleraChatSend", 4);
	api.endGame = (int (WINAPI *)(void))Resolve("kailleraEndGame", 0);
	if (!api.init || !api.shutdown || !api.setInfos || !api.selectServerDialog || !api.modifyPlayValues ||
		!api.chatSend || !api.endGame)
	{
		FreeLibrary(api.dll);
		memset(&api, 0, sizeof(api));
		*error = "kailleraclient.dll does not export the Kaillera client API.";
		return false;
	}
	kailleraVersion.clear();
	if (api.getVersion)
	{
		char version[64];
		memset(version, 0, sizeof(version));
		api.getVersion(version);
		version[sizeof(version) - 1] = 0;
		kailleraVersion = version;
	}
	return true;
}

static void UnloadApi(void)
{
	if (!api.dll)
		return;
	FreeLibrary(api.dll);
	memset(&api, 0, sizeof(api));
}

// Asks the client's windows (top-level windows of this process created by the DLL) to close.
// n02 draws its windows with JUCE: class "JUCE_<n>", no instance handle. n02 v0.18 ignores
// WM_CLOSE on its server window while a game room is open (the room is a modal component inside
// it, centred, 650x275, its close button 307 px right of and 124 px above the window's centre,
// at any window size), so the room's close button is clicked first: JUCE takes the position
// of posted mouse messages from lParam. The point lies outside n02's other windows (server
// list, peer-to-peer), and on the server window without a room it is in the user list, where a
// click only selects a row.
static BOOL CALLBACK CloseClientWindow(HWND hwnd, LPARAM)
{
	DWORD pid = 0;
	GetWindowThreadProcessId(hwnd, &pid);
	if (pid != GetCurrentProcessId() || hwnd == hAppWnd || !IsWindowVisible(hwnd))
		return TRUE;
	char cls[64];
	if (!GetClassNameA(hwnd, cls, sizeof(cls)))
		cls[0] = 0;
	const bool juce = !strncmp(cls, "JUCE_", 5);
	if ((HMODULE)GetWindowLongPtr(hwnd, GWLP_HINSTANCE) != api.dll && !juce)
		return TRUE;
	RECT rc;
	if (juce && GetClientRect(hwnd, &rc))
	{
		const int x = rc.right / 2 + 307, y = rc.bottom / 2 - 124;
		if (x > 0 && y > 0 && x < rc.right && y < rc.bottom)
		{
			const LPARAM at = MAKELPARAM(x, y);
			PostMessage(hwnd, WM_MOUSEMOVE, 0, at);
			PostMessage(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, at);
			PostMessage(hwnd, WM_LBUTTONUP, 0, at);
		}
	}
	PostMessage(hwnd, WM_CLOSE, 0, 0);
	return TRUE;
}

static void CloseClientWindows(void)
{
	if (api.dll)
		EnumWindows(CloseClientWindow, 0);
}

// n02 v0.18 answers WM_CLOSE on its server window ("Connected to ...") by disconnecting and showing
// the server list again, which needs another WM_CLOSE: a deferred exit keeps closing the client's
// windows until kailleraSelectServerDialog returns.
static volatile LONG closerRunning = 0;

static DWORD WINAPI CloseClientThread(LPVOID)
{
	for (int i = 0; i < 40 && clientOpen && exitDeferred; i++)
	{
		CloseClientWindows();
		Sleep(500);
	}
	InterlockedExchange(&closerRunning, 0);
	return 0;
}

static void CloseClientUntilClosed(void)
{
	if (InterlockedCompareExchange(&closerRunning, 1, 0) != 0)
		return;
	HANDLE thread = CreateThread(NULL, 0, CloseClientThread, NULL, 0, NULL);
	if (thread)
		CloseHandle(thread);
	else
	{
		InterlockedExchange(&closerRunning, 0);
		CloseClientWindows();
	}
}

// ---- game list ---------------------------------------------------------------------------------
static void BuildGameList(void)
{
	HCURSOR old = SetCursor(LoadCursor(NULL, IDC_WAIT));
	FK_RomCatalogScan();
	FK_RomCatalogAddLoaded();
	SetCursor(old);
	const std::vector<FK_RomEntry> list = FK_RomCatalogList();
	games.clear();
	gameList.clear();
	for (size_t i = 0; i < list.size(); i++)
	{
		std::string title = Utf8ToAcp(list[i].title);
		if (title.empty() || title.size() > 250 || games.count(title))
			continue;
		games[title] = list[i];
		gameList.insert(gameList.end(), title.begin(), title.end());
		gameList.push_back(0);
	}
	// Kaillera lobby conventions: rooms for chatting only.
	gameList.insert(gameList.end(), kChatEntry, kChatEntry + sizeof(kChatEntry));
	gameList.insert(gameList.end(), kAwayEntry, kAwayEntry + sizeof(kAwayEntry));
	gameList.push_back(0);
}

// ---- server label ------------------------------------------------------------------------------
// n02.ini beside the executable: [transport] active= is n02.kaillera (server) or n02.p2p (peer to
// peer, settings in [p2p]). For a server, [kaillera] ip= is the last server and
// servers_ip<N>/servers_name<N> hold the saved server list, so a known address gets its name.
static bool PeerToPeer(void)
{
	return FK_ReadN02SectionValue(ExeDir(), "transport", "active") == "n02.p2p";
}

// Kaillera nickname for the movie authors: the nick of the n02 mode in use (the name the peers'
// clients show in chat), else nick= anywhere in n02.ini (exe folder, ROM folder), else the netplay
// nickname.
static std::string KailleraNick(void)
{
	const std::string nick = FK_ReadN02SectionValue(ExeDir(), PeerToPeer() ? "p2p" : "kaillera", "nick");
	return nick.empty() ? FK_KailleraNickname(ExeDir(), FK_RomCatalogGetFolder()) : nick;
}

static std::string ServerLabel(int player)
{
	const std::string dir = ExeDir();
	if (PeerToPeer())
	{
		// The host (player 1) listens on its port; the others connected to [p2p] ip=.
		if (player == 1)
		{
			const std::string port = FK_ReadN02SectionValue(dir, "p2p", "port");
			return port.empty() ? std::string("p2p host") : "p2p UDP port " + port;
		}
		const std::string peer = FK_ReadN02SectionValue(dir, "p2p", "ip");
		return peer.empty() ? std::string("p2p") : "p2p " + peer;
	}
	std::string ip = FK_ReadN02SectionValue(dir, "kaillera", "ip");
	if (ip.empty())
		ip = FK_ReadN02Value(dir, "ip");
	if (ip.empty())
		return "unknown server";
	const int count = atoi(FK_ReadN02Value(dir, "servers_ip_count").c_str());
	for (int i = 0; i < count && i < 1000; i++)
	{
		const char *formats[2] = { "servers_ip%d", "servers_ip_%d" };
		const char *names[2] = { "servers_name%d", "servers_name_%d" };
		for (int f = 0; f < 2; f++)
		{
			char key[40];
			snprintf(key, sizeof(key), formats[f], i);
			if (FK_ReadN02Value(dir, key) != ip)
				continue;
			snprintf(key, sizeof(key), names[f], i);
			const std::string name = FK_ReadN02Value(dir, key);
			if (!name.empty() && name != ip)
				return name + " (" + ip + ")";
		}
	}
	return ip;
}

// ---- transport ---------------------------------------------------------------------------------
static int TransportPlay(void *values, int size, void *)
{
	return api.modifyPlayValues ? api.modifyPlayValues(values, size) : -1;
}

static int TransportChat(const char *text, void *)
{
	if (!api.chatSend)
		return -1;
	std::string a = Utf8ToAcp(text);
	if (a.empty())
		a = text;
	std::vector<char> buf(a.begin(), a.end());
	buf.push_back(0);
	return api.chatSend(&buf[0]);
}

static void WINAPI ChatCallback(char *nick, char *text)
{
	const std::string n = KailleraTextToUtf8(nick);
	const std::string t = KailleraTextToUtf8(text);
	FK_KailleraReceiveChat(n.c_str(), t.c_str());
}

static void WINAPI DropCallback(char *nick, int player)
{
	const std::string n = KailleraTextToUtf8(nick);
	FK_KailleraPlayerDropped(n.c_str(), player);
}

// ---- tests: FCEUXK_KAILLERA_TRACE=<file> logs a RAM+battery CRC per frame ------------------------
static void TraceOpen(void)
{
	char path[MAX_PATH];
	DWORD n = GetEnvironmentVariableA("FCEUXK_KAILLERA_TRACE", path, sizeof(path));
	if (n > 0 && n < sizeof(path))
		traceFile = fopen(path, "a");
	char seed[16];
	n = GetEnvironmentVariableA("FCEUXK_KAILLERA_TEST_INPUT", seed, sizeof(seed));
	FK_KailleraSetTestInput(n > 0 && n < sizeof(seed) ? (uint32_t)strtoul(seed, NULL, 10) : 0);
}

static void TraceFrame(uint64_t frame)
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

static void TraceLine(const char *what, uint64_t frame)
{
	if (traceFile)
		fprintf(traceFile, "%s %llu\n", what, (unsigned long long)frame);
}

// ---- the game ------------------------------------------------------------------------------------
static bool bgRunForced = false;

bool FK_KailleraWinForcedBackgroundRun(void)
{
	return bgRunForced;
}

static void RunGame(void)
{
	const bool bgrun = (eoptions & EO_BGRUN) != 0;
	eoptions |= EO_BGRUN;   // the other players wait for every frame, also when unfocused
	bgRunForced = !bgrun;
	const bool wasEnabled = IsWindowEnabled(hAppWnd) != 0;
	if (!wasEnabled)
		EnableWindow(hAppWnd, TRUE);
	SetForegroundWindow(hAppWnd);

	TraceOpen();
	uint64_t frames = 0;
	int lastMode = -1;
	std::string shownStatus;
	DWORD statusTime = 0;
	DWORD lastPump = 0;
	int waits = 0;
	while (FK_KailleraActive() && GameInfo)
	{
		if (traceFile)
		{
			// Mode changes: S = synchronizing (startup), P = playing, T = savestate transfer.
			const int mode = FK_KailleraWantsFrame() ? 1 : 0;
			if (mode != lastMode)
				TraceLine(mode ? "P" : "S", frames);
			lastMode = mode;
		}
		if (FK_KailleraWantsFrame())
		{
			if (FCEUI_EmulationPaused())
			{
				FCEUI_SetEmulationPaused(0);
				FCEU_DispMessage("Pause is not available in Kaillera games.", 0);
			}
			uint8 *gfx = 0;
			int32 *sound = 0;
			int32 ssize = 0;
			FCEUI_Emulate(&gfx, &sound, &ssize, 0);
			if (gfx)
				TraceFrame(frames++);
			FCEUD_Update(gfx, sound, ssize);
		}
		else
		{
			const int r = FK_KailleraSyncStep();
			const DWORD now = GetTickCount();
			if (now - lastPump >= 15 || r == FK_KSync::STEP_WAIT)
			{
				UpdateFCEUWindow();   // messages, without throttling the transfer
				lastPump = now;
			}
			// kailleraModifyPlayValues returns 0 only while the client buffers its frame delay
			// at the start of a game (each call still sends a value); it blocks otherwise. Like
			// Snes9x++, call again at once: a sleep here delays every player in the lockstep.
			// Sleep only if a client keeps returning 0, so a misbehaving one cannot spin the CPU.
			waits = r == FK_KSync::STEP_WAIT ? waits + 1 : 0;
			if (waits > 64)
				Sleep(1);
		}
		if (closeGame)
		{
			FCEUI_CloseGame();
			GameInfo = NULL;
		}
		FK_KailleraPoll();
		const std::string status = FK_KailleraStatusText();
		// The progress changes about 100 times per transfer, and setting the window title took
		// long enough that doing it every time made transfers on a fast connection take up to
		// twice as long (every player waits for the slowest one in the lockstep). Progress is
		// refreshed at most every 200 ms (like the Qt port); the start and the end show at once.
		const DWORD statusNow = GetTickCount();
		if (status != shownStatus && (status.empty() || shownStatus.empty() || statusNow - statusTime >= 200))
		{
			if (status.empty())
				SetMainWindowText();
			else
			{
				SetMainWindowText();
				char title[512];
				GetWindowTextA(hAppWnd, title, sizeof(title));
				SetWindowTextA(hAppWnd, (std::string(title) + " - " + status).c_str());
			}
			shownStatus = status;
			statusTime = statusNow;
		}
	}
	if (traceFile)
	{
		TraceLine("E", frames);
		fclose(traceFile);
		traceFile = NULL;
	}
	if (!shownStatus.empty())
		SetMainWindowText();
	if (!bgrun)
		eoptions &= ~EO_BGRUN;
	bgRunForced = false;
	if (!wasEnabled)
		EnableWindow(hAppWnd, FALSE);
}

static bool SameAsLoaded(const FK_RomEntry &entry)
{
	FK_LoadedRom loaded;
	return GameInfo && FK_RomGetLoaded(&loaded, false) && !memcmp(loaded.entry.sha256, entry.sha256, 32);
}

static int RunGameCallback(const std::string &title, int player, int numplayers)
{
	if (inGame)
		return 0;
	if (title == kChatEntry || title == kAwayEntry)
		return 0;   // chat rooms: the client handles them
	std::map<std::string, FK_RomEntry>::const_iterator it = games.find(title);
	if (it == games.end())
	{
		api.endGame();
		MessageBoxA(hAppWnd, ("\"" + title + "\" is not in your ROM list. Put the ROM in the ROM folder "
			"(Netplay > Automatic Movies and Chat...) and open Kaillera again.").c_str(), "Kaillera", MB_OK | MB_ICONERROR);
		return 0;
	}
	const FK_RomEntry entry = it->second;
	if (!SameAsLoaded(entry))
	{
		const std::string path = entry.sessionOnly ? entry.path : Utf8ToAcp(entry.path);
		if (!ALoad(path.c_str()) || !GameInfo || !SameAsLoaded(entry))
		{
			api.endGame();
			MessageBoxA(hAppWnd, ("Could not load " + path).c_str(), "Kaillera", MB_OK | MB_ICONERROR);
			return 0;
		}
	}

	FK_KailleraGame g;
	g.localPlayer = player;
	g.playerCount = numplayers;
	g.serverLabel = ServerLabel(player);
	g.nickname = KailleraNick();
	g.allowStateTransfer = fkKailleraStateTransfer != 0;
	g.sendBattery = fkKailleraSendBattery != 0;
	FK_KSyncTransport transport;
	transport.playValues = TransportPlay;
	transport.chatSend = TransportChat;
	std::string error;
	if (!FK_KailleraBegin(transport, g, &error))
	{
		api.endGame();
		MessageBoxA(hAppWnd, Utf8ToAcp(error).c_str(), "Kaillera", MB_OK | MB_ICONERROR);
		return 0;
	}
	inGame = true;
	RunGame();
	FK_KailleraEnd();
	api.endGame();   // also when the game ended locally, so the client leaves the game
	inGame = false;
	const std::string reason = FK_KailleraEndReason();
	FK_ChatSystem(("Kaillera: " + reason).c_str());
	FCEU_DispMessage("%s", 0, Utf8ToAcp(reason).c_str());
	if (exitDeferred)
		CloseClientUntilClosed();
	return 0;
}

// The game must run on FCEUX's thread (window, DirectX, emulator state). Kaillera clients call
// gameCallback from the thread that called kailleraSelectServerDialog; if a client used another
// thread, the request is handed to the main thread's message loop, which the client keeps running.
namespace
{
#ifndef HWND_MESSAGE
#define HWND_MESSAGE ((HWND)-3)
#endif
const UINT WM_FK_KAILLERA_RUN = WM_APP + 0x4A5;
DWORD mainThreadId = 0;
HWND messageWindow = NULL;

struct RunRequest
{
	std::string game;
	int player, players;
	HANDLE picked, done;
	volatile LONG state;   // 0 waiting, 1 taken by the main thread, 2 given up by the caller
};
}

static LRESULT CALLBACK MessageWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (msg != WM_FK_KAILLERA_RUN)
		return DefWindowProc(hwnd, msg, wParam, lParam);
	RunRequest *r = (RunRequest *)lParam;
	if (InterlockedCompareExchange(&r->state, 1, 0) != 0)
	{
		CloseHandle(r->picked);
		CloseHandle(r->done);
		delete r;   // the caller gave up
		return 0;
	}
	SetEvent(r->picked);
	RunGameCallback(r->game, r->player, r->players);
	SetEvent(r->done);
	return 0;
}

static int WINAPI GameCallback(char *game, int player, int numplayers)
{
	if (!game)
		return 0;
	if (GetCurrentThreadId() == mainThreadId || !messageWindow)
		return RunGameCallback(game, player, numplayers);
	RunRequest *r = new RunRequest;
	r->game = game;
	r->player = player;
	r->players = numplayers;
	r->picked = CreateEvent(NULL, TRUE, FALSE, NULL);
	r->done = CreateEvent(NULL, TRUE, FALSE, NULL);
	r->state = 0;
	PostMessage(messageWindow, WM_FK_KAILLERA_RUN, 0, (LPARAM)r);
	if (WaitForSingleObject(r->picked, 15000) != WAIT_OBJECT_0 && InterlockedCompareExchange(&r->state, 2, 0) == 0)
	{
		api.endGame();
		return 0;   // the main thread is not processing messages; it frees the request if it ever does
	}
	WaitForSingleObject(r->done, INFINITE);
	CloseHandle(r->picked);
	CloseHandle(r->done);
	delete r;
	return 0;
}
// ---- tests: FCEUXK_KAILLERA_SMOKE=<report file> --------------------------------------------------
// Netplay > Kaillera... loads the DLL, reports kailleraGetVersion and the game list given to
// kailleraSetInfos, then (if FCEUXK_KAILLERA_SMOKE_DIALOG=1) opens the client window and closes
// it after two seconds the way a deferred exit does.
static FILE *smokeFile = NULL;

// Runs on its own thread: the client's modal loop does not dispatch FCEUXK's timers.
static DWORD WINAPI SmokeCloseThread(LPVOID)
{
	Sleep(2000);
	if (smokeFile)
		fprintf(smokeFile, "main window enabled while the client is open: %d\n", IsWindowEnabled(hAppWnd) ? 1 : 0);
	CloseClientWindows();
	return 0;
}

static bool SmokeMode(char *path, size_t size)
{
	DWORD n = GetEnvironmentVariableA("FCEUXK_KAILLERA_SMOKE", path, (DWORD)size);
	return n > 0 && n < size;
}

// ---- client --------------------------------------------------------------------------------------
static void OpenClient(HWND hWnd)
{
	if (clientOpen)
	{
		MessageBoxA(hWnd, inGame ? "A Kaillera game is running. Use Netplay > Disconnect to leave it."
			: "The Kaillera window is already open.", "Kaillera", MB_OK | MB_ICONINFORMATION);
		return;
	}
	if (FK_SessionActive())
	{
		MessageBoxA(hWnd, "Leave the current online game first.", "Kaillera", MB_OK | MB_ICONINFORMATION);
		return;
	}
	std::string error;
	if (!LoadApi(&error))
	{
		MessageBoxA(hWnd, Utf8ToAcp(error).c_str(), "Kaillera", MB_OK | MB_ICONERROR);
		return;
	}
	BuildGameList();
	memset(&infos, 0, sizeof(infos));
	infos.appName = appName;
	infos.gameList = &gameList[0];
	infos.gameCallback = GameCallback;
	infos.chatReceivedCallback = ChatCallback;
	infos.clientDroppedCallback = DropCallback;
	infos.moreInfosCallback = NULL;
	api.init();
	api.setInfos(&infos);

	char smokePath[MAX_PATH];
	const bool smoke = SmokeMode(smokePath, sizeof(smokePath));
	bool showDialog = true;
	if (smoke)
	{
		smokeFile = fopen(smokePath, "w");
		if (smokeFile)
		{
			fprintf(smokeFile, "version: %s\n", kailleraVersion.c_str());
			fprintf(smokeFile, "app: %s\n", infos.appName);
			int count = 0;
			for (const char *p = infos.gameList; *p; p += strlen(p) + 1)
				count++;
			fprintf(smokeFile, "games: %d\n", count);
			for (const char *p = infos.gameList; *p; p += strlen(p) + 1)
				fprintf(smokeFile, "game: %s\n", p);
			fprintf(smokeFile, "server label: %s\n", ServerLabel(1).c_str());
		}
		// 0: list only; 1: open the window and close it after two seconds; 2: open it (the test closes FCEUXK).
		char dialog[8];
		const bool mode = GetEnvironmentVariableA("FCEUXK_KAILLERA_SMOKE_DIALOG", dialog, sizeof(dialog)) == 1;
		showDialog = mode && (dialog[0] == '1' || dialog[0] == '2');
		if (mode && dialog[0] == '1')
		{
			HANDLE thread = CreateThread(NULL, 0, SmokeCloseThread, NULL, 0, NULL);
			if (thread)
				CloseHandle(thread);
		}
	}
	if (showDialog)
	{
		clientOpen = true;
		api.selectServerDialog(hWnd);
		clientOpen = false;
	}
	if (smokeFile)
	{
		fprintf(smokeFile, "client closed\n");
		fclose(smokeFile);
		smokeFile = NULL;
	}
	api.shutdown();
	UnloadApi();
	games.clear();
	gameList.clear();
	if (exitDeferred)
	{
		exitDeferred = false;
		DoFCEUExit();
	}
}

// ---- options -------------------------------------------------------------------------------------
static INT_PTR CALLBACK OptionsProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM)
{
	switch (msg)
	{
	case WM_INITDIALOG:
	{
		CheckDlgButton(dlg, IDC_FK_KAILLERA_STATE, fkKailleraStateTransfer ? BST_CHECKED : BST_UNCHECKED);
		CheckDlgButton(dlg, IDC_FK_KAILLERA_BATTERY, fkKailleraSendBattery ? BST_CHECKED : BST_UNCHECKED);
		std::string nick = KailleraNick();
		std::string info = "Savestate transfers happen only if every player allows them. Your name in Kaillera "
			"movies: nick= from n02.ini beside FCEUXK (or in the ROM folder), else the netplay nickname. Now: ";
		info += nick.empty() ? std::string("(none)") : nick;
		SetDlgItemTextA(dlg, IDC_FK_KAILLERA_INFO, Utf8ToAcp(info).c_str());
		return TRUE;
	}
	case WM_COMMAND:
		switch (LOWORD(wParam))
		{
		case IDOK:
			fkKailleraStateTransfer = IsDlgButtonChecked(dlg, IDC_FK_KAILLERA_STATE) == BST_CHECKED;
			fkKailleraSendBattery = IsDlgButtonChecked(dlg, IDC_FK_KAILLERA_BATTERY) == BST_CHECKED;
			EndDialog(dlg, IDOK);
			return TRUE;
		case IDCANCEL:
			EndDialog(dlg, IDCANCEL);
			return TRUE;
		}
		break;
	}
	return FALSE;
}

// ---- driver interface ----------------------------------------------------------------------------
static bool InsertAfter(HMENU menu)
{
	const int count = GetMenuItemCount(menu);
	for (int i = 0; i < count; i++)
	{
		if (GetMenuItemID(menu, i) == ID_FK_KAILLERA)
		{
			InsertMenuA(menu, i + 1, MF_BYPOSITION | MF_STRING, ID_FK_KAILLERA_OPTIONS, "Kaillera &Options...");
			return true;
		}
		HMENU sub = GetSubMenu(menu, i);
		if (sub && InsertAfter(sub))
			return true;
	}
	return false;
}

void FK_KailleraWinInitMenu(HMENU menu)
{
	mainThreadId = GetCurrentThreadId();
	if (!messageWindow)
	{
		WNDCLASSA wc;
		memset(&wc, 0, sizeof(wc));
		wc.lpfnWndProc = MessageWindowProc;
		wc.hInstance = fceu_hInstance;
		wc.lpszClassName = "FCEUXKKailleraMessages";
		RegisterClassA(&wc);
		messageWindow = CreateWindowA("FCEUXKKailleraMessages", "", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, fceu_hInstance, NULL);
	}
	if (menu && GetMenuState(menu, ID_FK_KAILLERA_OPTIONS, MF_BYCOMMAND) == (UINT)-1)
		InsertAfter(menu);
}

bool FK_KailleraWinCommand(HWND hWnd, WORD id)
{
	switch (id)
	{
	case ID_FK_KAILLERA:
		OpenClient(hWnd);
		return true;
	case ID_FK_KAILLERA_OPTIONS:
		DialogBox(fceu_hInstance, MAKEINTRESOURCE(IDD_FK_KAILLERA_OPTIONS), hWnd, OptionsProc);
		return true;
	case ID_FK_DISCONNECT:
		// Native netplay handles Disconnect when no Kaillera game runs.
		if (!FK_KailleraSessionOpen())
			return false;
		FK_KailleraRequestEnd("You left the Kaillera game.");
		return true;
	default:
		return false;
	}
}

bool FK_KailleraWinClientOpen(void)
{
	return clientOpen;
}

bool FK_KailleraWinDeferExit(void)
{
	if (!clientOpen)
		return false;
	exitDeferred = true;
	if (inGame)
		FK_KailleraRequestEnd("FCEUXK is closing.");
	else
		CloseClientUntilClosed();
	return true;
}
