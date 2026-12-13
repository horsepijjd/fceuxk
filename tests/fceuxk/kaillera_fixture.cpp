// FCEUXK test fixture: a fake kailleraclient.dll that connects 1-4 FCEUXK processes on one
// machine through shared memory, like a Kaillera server: the n-th kailleraModifyPlayValues call
// of every player becomes the n-th result for everyone (after FKFIX_DELAY calls), chat lines go to
// every player including the sender, and kailleraEndGame drops the player (zeros, drop callback).
// Build and use: tests/fceuxk/run_kaillera_e2e.ps1.
//
// Environment (read when the client "window" opens):
//   FKFIX_SESSION  shared memory name        FKFIX_PLAYER   1-4 (0 = list only, no game)
//   FKFIX_PLAYERS  players in the game       FKFIX_DELAY    frame delay (default 3)
//   FKFIX_GAME     substring of the game title to start (default: first game)
//   FKFIX_STARTUP_WINDOW  calls at the start of a game that behave like n02 v0.18 (default 60):
//                  the call-0 value is sent instead of the given one and returned in every slot
//   FKFIX_LOG      log file
// The window ("Kaillera fixture") stays open after the game until it gets WM_CLOSE.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

namespace
{
struct Infos
{
	char *appName;
	char *gameList;
	int (WINAPI *gameCallback)(char *game, int player, int numplayers);
	void (WINAPI *chatReceivedCallback)(char *nick, char *text);
	void (WINAPI *clientDroppedCallback)(char *nick, int playernb);
	void (WINAPI *moreInfosCallback)(char *gamename);
};

const int kRing = 8192;
const int kSlot = 32;            // the real n02 peer-to-peer limit (p2p_modify_play_values)
const int kChat = 256;

struct ChatMsg
{
	volatile LONG ready;
	LONG from;
	char text[256];
};

struct Shared
{
	volatile LONG written[4];    // ticks written by each player
	volatile LONG consumed[4];   // ticks read by each player
	volatile LONG ended[4];
	volatile LONG endTick[4];
	volatile LONG chatCount;
	ChatMsg chat[kChat];
	char nicks[4][32];           // each player's nick (n02.ini nick=, like n02)
	unsigned char ring[kRing][4][kSlot];
};

HINSTANCE module;
Infos callbacks;
std::string gameList;           // copy of the list (NUL separated)
std::string appName;
HANDLE mapping;
Shared *shared;
int me = -1;                    // player index 0-3
int players = 0;
int delay = 3;
int startupWindow = 60;        // n02 v0.18: the first 60 calls repeat the call-0 value
std::vector<unsigned char> firstValue;
LONG calls = 0;
int gameSize = 0;                // the value size of this game (Kaillera servers need a fixed size)
LONG chatSeen = 0;
bool inGame = false;
bool droppedSeen[4];
FILE *logFile;
HWND window;

void Log(const char *fmt, ...)
{
	if (!logFile)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(logFile, fmt, ap);
	va_end(ap);
	fputc('\n', logFile);
	fflush(logFile);
}

std::string Env(const char *name)
{
	char buf[1024];
	DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
	return n > 0 && n < sizeof(buf) ? std::string(buf, n) : std::string();
}

std::string Nick(int index)
{
	if (shared && index >= 0 && index < 4 && shared->nicks[index][0])
		return std::string(shared->nicks[index], strnlen(shared->nicks[index], sizeof(shared->nicks[index])));
	char buf[32];
	snprintf(buf, sizeof(buf), "fixture-p%d", index + 1);
	return buf;
}

void PollChat()
{
	if (!shared)
		return;
	const LONG count = shared->chatCount;
	while (chatSeen < count && chatSeen < kChat)
	{
		const ChatMsg &m = shared->chat[chatSeen];
		if (!m.ready)
			break;
		chatSeen++;
		std::string nick = Nick(m.from);
		std::string text(m.text);
		Log("chat from %s: %s", nick.c_str(), text[0] == '\r' ? "(sentinel)" : text.c_str());
		if (inGame && callbacks.chatReceivedCallback)
			callbacks.chatReceivedCallback(&nick[0], &text[0]);
	}
}

void PollDrops()
{
	for (int p = 0; p < players; p++)
	{
		if (p != me && shared->ended[p] && !droppedSeen[p])
		{
			droppedSeen[p] = true;
			Log("player %d dropped", p + 1);
			std::string nick = Nick(p);
			if (inGame && callbacks.clientDroppedCallback)
				callbacks.clientDroppedCallback(&nick[0], p + 1);
		}
	}
}

void StartGame()
{
	const std::string want = Env("FKFIX_GAME");
	std::string chosen;
	for (const char *g = gameList.c_str(); *g; g += strlen(g) + 1)
	{
		if (chosen.empty() && (want.empty() || strstr(g, want.c_str())))
			chosen = g;
	}
	Log("game: %s", chosen.c_str());
	if (chosen.empty() || me < 0)
		return;
	inGame = true;
	const int r = callbacks.gameCallback(&chosen[0], me + 1, players);
	inGame = false;
	Log("gameCallback returned %d after %ld calls", r, (long)calls);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch (msg)
	{
	case WM_TIMER:
		if (wParam == 1)
		{
			KillTimer(hwnd, 1);
			StartGame();
		}
		return 0;
	case WM_CLOSE:
		Log("window closed");
		DestroyWindow(hwnd);
		return 0;
	}
	return DefWindowProcA(hwnd, msg, wParam, lParam);
}
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
		module = instance;
	return TRUE;
}

extern "C" __declspec(dllexport) int WINAPI kailleraGetVersion(char *version)
{
	strcpy(version, "fixture 1");
	return 0;
}

extern "C" __declspec(dllexport) int WINAPI kailleraInit(void)
{
	return 0;
}

extern "C" __declspec(dllexport) int WINAPI kailleraShutdown(void)
{
	if (shared)
		UnmapViewOfFile(shared);
	if (mapping)
		CloseHandle(mapping);
	shared = NULL;
	mapping = NULL;
	if (logFile)
		fclose(logFile);
	logFile = NULL;
	return 0;
}

extern "C" __declspec(dllexport) int WINAPI kailleraSetInfos(Infos *infos)
{
	callbacks = *infos;
	appName = infos->appName ? infos->appName : "";
	gameList.clear();
	for (const char *g = infos->gameList; g && *g; g += strlen(g) + 1)
		gameList.append(g, strlen(g) + 1);
	gameList.push_back(0);
	return 0;
}

extern "C" __declspec(dllexport) int WINAPI kailleraSelectServerDialog(HWND parent)
{
	const std::string log = Env("FKFIX_LOG");
	if (!log.empty())
		logFile = fopen(log.c_str(), "a");
	int count = 0;
	for (const char *g = gameList.c_str(); *g; g += strlen(g) + 1)
		count++;
	Log("app: %s", appName.c_str());
	Log("games: %d", count);
	me = atoi(Env("FKFIX_PLAYER").c_str()) - 1;
	players = atoi(Env("FKFIX_PLAYERS").c_str());
	if (!Env("FKFIX_STARTUP_WINDOW").empty())
		startupWindow = atoi(Env("FKFIX_STARTUP_WINDOW").c_str());
	if (!Env("FKFIX_DELAY").empty())
		delay = atoi(Env("FKFIX_DELAY").c_str());
	if (players < 1 || players > 4 || me >= players)
		me = -1;
	if (me >= 0)
	{
		const std::string name = "FKFIX_" + Env("FKFIX_SESSION");
		mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(Shared), name.c_str());
		shared = mapping ? (Shared *)MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared)) : NULL;
		if (!shared)
			me = -1;
	}
	if (me >= 0)
	{
		// The nick a real n02 would use: [kaillera] nick= of the n02.ini beside the DLL.
		char path[MAX_PATH], nick[32] = {0};
		DWORD n = GetModuleFileNameA(module, path, MAX_PATH);
		while (n > 0 && path[n - 1] != '\\')
			n--;
		if (n > 0 && n + 8 < MAX_PATH)
		{
			strcpy(path + n, "n02.ini");
			GetPrivateProfileStringA("kaillera", "nick", "", nick, sizeof(nick), path);
		}
		memcpy(shared->nicks[me], nick, sizeof(nick));
		Log("nick: %s", nick);
	}
	calls = 0;
	gameSize = 0;
	chatSeen = 0;
	memset(droppedSeen, 0, sizeof(droppedSeen));

	WNDCLASSA wc;
	memset(&wc, 0, sizeof(wc));
	wc.lpfnWndProc = WndProc;
	wc.hInstance = module;
	wc.lpszClassName = "FKFixtureKaillera";
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);
	wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
	RegisterClassA(&wc);
	char title[64];
	snprintf(title, sizeof(title), "Kaillera fixture P%d", me + 1);
	window = CreateWindowA("FKFixtureKaillera", title, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
		CW_USEDEFAULT, CW_USEDEFAULT, 260, 80, parent, NULL, module, NULL);
	if (me >= 0)
		SetTimer(window, 1, 300, NULL);
	MSG msg;
	while (IsWindow(window))
	{
		const BOOL r = GetMessageA(&msg, NULL, 0, 0);
		if (r <= 0)
		{
			if (r == 0)
				PostQuitMessage((int)msg.wParam);
			break;
		}
		TranslateMessage(&msg);
		DispatchMessageA(&msg);
	}
	window = NULL;
	UnregisterClassA("FKFixtureKaillera", module);
	Log("dialog closed");
	return 0;
}

extern "C" __declspec(dllexport) int WINAPI kailleraModifyPlayValues(void *values, int size)
{
	if (!inGame || me < 0 || size < 1 || size > kSlot || shared->ended[me])
		return -1;
	if (gameSize && size != gameSize)
	{
		Log("value size changed from %d to %d", gameSize, size);
		return -1;
	}
	gameSize = size;
	const LONG c = calls++;
	if (c == 0)
		firstValue.assign((unsigned char *)values, (unsigned char *)values + size);
	const bool window = c < startupWindow;
	// The ring is shared: wait until every active player has read the slot we overwrite.
	DWORD start = GetTickCount();
	for (;;)
	{
		LONG oldest = c;
		for (int p = 0; p < players; p++)
		{
			if (!shared->ended[p] && shared->consumed[p] < oldest)
				oldest = shared->consumed[p];
		}
		if (c - oldest < kRing - 16)
			break;
		if (GetTickCount() - start > 60000)
			return -1;
		Sleep(1);
	}
	memcpy(shared->ring[c % kRing][me], window ? (const void *)&firstValue[0] : values, size);
	MemoryBarrier();
	InterlockedExchange(&shared->written[me], c + 1);
	PollChat();
	PollDrops();
	if (c < delay)
		return 0;
	const LONG tick = c - delay;
	if (window)
	{
		// n02 v0.18 returns its own first value in every slot; the real tick is never returned.
		for (int p = 0; p < players; p++)
			memcpy((unsigned char *)values + p * size, &firstValue[0], size);
		InterlockedExchange(&shared->consumed[me], tick + 1);
		return players * size;
	}
	start = GetTickCount();
	for (;;)
	{
		bool ready = true;
		for (int p = 0; p < players; p++)
		{
			const bool gone = shared->ended[p] && tick >= shared->endTick[p];
			if (!gone && shared->written[p] <= tick)
				ready = false;
		}
		if (ready)
			break;
		if (GetTickCount() - start > 60000)
		{
			Log("timeout waiting for tick %ld", (long)tick);
			return -1;
		}
		Sleep(0);
		PollChat();
	}
	MemoryBarrier();
	unsigned char *out = (unsigned char *)values;
	for (int p = 0; p < players; p++)
	{
		const bool gone = shared->ended[p] && tick >= shared->endTick[p];
		if (gone)
			memset(out + p * size, 0, size);
		else
			memcpy(out + p * size, shared->ring[tick % kRing][p], size);
	}
	InterlockedExchange(&shared->consumed[me], tick + 1);
	PollDrops();
	return players * size;
}

extern "C" __declspec(dllexport) int WINAPI kailleraChatSend(char *text)
{
	if (!inGame || me < 0 || !text)
		return -1;
	const LONG i = InterlockedIncrement(&shared->chatCount) - 1;
	if (i >= kChat)
		return -1;
	shared->chat[i].from = me;
	strncpy(shared->chat[i].text, text, sizeof(shared->chat[i].text) - 1);
	shared->chat[i].text[sizeof(shared->chat[i].text) - 1] = 0;
	MemoryBarrier();
	InterlockedExchange(&shared->chat[i].ready, 1);
	return 0;
}

extern "C" __declspec(dllexport) int WINAPI kailleraEndGame(void)
{
	if (me >= 0 && shared && !shared->ended[me])
	{
		shared->endTick[me] = shared->written[me];
		MemoryBarrier();
		InterlockedExchange(&shared->ended[me], 1);
		Log("endGame after %ld calls", (long)calls);
	}
	return 0;
}
