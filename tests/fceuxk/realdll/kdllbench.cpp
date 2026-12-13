// kdllbench: measures how a real kailleraclient.dll behaves when kailleraModifyPlayValues is
// called back-to-back (no throttle) with a fixed 5-byte value, and at 60 calls/s.
// Usage: kdllbench <dll path> <log file> [calls] [game name]
// The client window opens; connect, create or join the game "<game name>" and start it.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

struct KailleraInfos
{
	char *appName;
	char *gameList;
	int (WINAPI *gameCallback)(char *game, int player, int numplayers);
	void (WINAPI *chatReceivedCallback)(char *nick, char *text);
	void (WINAPI *clientDroppedCallback)(char *nick, int playernb);
	void (WINAPI *moreInfosCallback)(char *gamename);
};

static HMODULE dll;
static int (WINAPI *kInit)(void);
static int (WINAPI *kShutdown)(void);
static int (WINAPI *kSetInfos)(KailleraInfos *);
static int (WINAPI *kSelect)(HWND);
static int (WINAPI *kPlay)(void *, int);
static int (WINAPI *kChat)(char *);
static int (WINAPI *kEnd)(void);
static int (WINAPI *kVersion)(char *);
static FILE *logFile;
static FILE *traceFile;   // every tick: phase, call, length, values (compare the players' files)
static int phaseNo;
static int totalCalls = 3000;

static FARPROC Resolve(const char *name, int argBytes)
{
	FARPROC p = GetProcAddress(dll, name);
	if (!p)
	{
		char d[64];
		snprintf(d, sizeof(d), "_%s@%d", name, argBytes);
		p = GetProcAddress(dll, d);
	}
	return p;
}

static double Now()
{
	static LARGE_INTEGER f;
	LARGE_INTEGER c;
	if (!f.QuadPart)
		QueryPerformanceFrequency(&f);
	QueryPerformanceCounter(&c);
	return (double)c.QuadPart / (double)f.QuadPart;
}

static void Log(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfprintf(logFile, fmt, ap);
	va_end(ap);
	fflush(logFile);
}

static void WINAPI Chat(char *nick, char *text)
{
	std::string t;
	for (const char *p = text ? text : ""; *p; p++)
	{
		char e[8];
		if ((unsigned char)*p < 0x20)
			snprintf(e, sizeof(e), "\\x%02x", (unsigned char)*p);
		else
			e[0] = *p, e[1] = 0;
		t += e;
	}
	Log("chat <%s> %s\n", nick ? nick : "", t.c_str());
}
static void WINAPI Drop(char *nick, int p) { Log("drop %s %d\n", nick ? nick : "", p); }

// Phase: `count` calls; pace = 0 back-to-back, else calls per second. Payload varies per call
// (like transfer data) when vary, else constant (like idle padding).
static bool Phase(const char *name, int player, int count, int pace, bool vary)
{
	unsigned char buf[5 * 8];
	int zeros = 0, ticks = 0, maxSlots = 0, firstTick = -1;
	unsigned long long bytes = 0;
	double start = Now(), longest = 0, prev = start;
	unsigned int x = 0x12345678u * (unsigned)player;
	int mismatches = 0;
	for (int i = 0; i < count; i++)
	{
		if (pace)
		{
			double due = start + (double)i / pace;
			while (Now() < due)
				Sleep(0);
		}
		memset(buf, 0, sizeof(buf));
		buf[0] = (unsigned char)player;
		if (vary)
		{
			x = x * 1664525u + 1013904223u;
			memcpy(buf + 1, &x, 4);
		}
		else
			buf[1] = 0xAA;
		const double t0 = Now();
		const int r = kPlay(buf, 5);
		const double t1 = Now();
		if (t1 - t0 > longest)
			longest = t1 - t0;
		if (r < 0)
		{
			Log("%s: call %d returned %d (game over)\n", name, i, r);
			return false;
		}
		if (r == 0)
			zeros++;
		else
		{
			if (traceFile)
			{
				fprintf(traceFile, "%d %d %d", phaseNo, i, r);
				for (int k = 0; k < r; k++)
					fprintf(traceFile, " %02x", buf[k]);
				fprintf(traceFile, "\n");
			}
			if (firstTick < 0)
				firstTick = i;
			ticks++;
			bytes += r;
			if (r / 5 > maxSlots)
				maxSlots = r / 5;
			for (int s = 0; s < r / 5; s++)
			{
				if (buf[s * 5] != s + 1)
					mismatches++;
			}
		}
		prev = t1;
	}
	phaseNo++;
	const double secs = Now() - start;
	Log("%s: %d calls in %.3f s = %.1f calls/s; %d returned 0 (first data at call %d), %d ticks, %d slots, "
		"longest call %.1f ms, %d slots without the player's id\n",
		name, count, secs, count / secs, zeros, firstTick, ticks, maxSlots, longest * 1000, mismatches);
	return true;
}

// Chat test (KDLLBENCH_CHATTEST=<seconds>): player 1 sends chat lines with candidate hidden
// prefixes, one every half second, then the game keeps running at 60 calls/s for <seconds> so
// the room window can be captured. Which lines the client shows tells which prefixes it hides;
// the log shows which ones still reach chatReceivedCallback.
static const char *const chatTests[] = {
	"line1 plain",
	"\r\nDAline2 crlf-DA",
	"\r\nFKN1 line3 crlf-FKN",
	"\r\nline4 crlf",
	"\nDAline5 lf-DA",
	"\rDAline6 cr-DA",
	"DAline7 DA",
	"\r\nDBline8 crlf-DB",
	"\r\nDline9 crlf-D",
	"\r\n\r\nline10 crlf-crlf",
	" \r\nDAline11 space-crlf-DA",
	"line12 plain end",
};

static void ChatTest(int player, int seconds)
{
	unsigned char buf[5 * 8];
	// KDLLBENCH_CHATLINES="2,3,4": only these lines (1-based), in this order
	int order[32], count = 0;
	const char *sel = getenv("KDLLBENCH_CHATLINES");
	const int all = (int)(sizeof(chatTests) / sizeof(chatTests[0]));
	for (const char *p = sel; p && *p && count < 32; )
	{
		const int n = atoi(p);
		if (n >= 1 && n <= all)
			order[count++] = n - 1;
		p = strchr(p, ',');
		if (p)
			p++;
	}
	if (!count)
		for (; count < all; count++)
			order[count] = count;
	const double start = Now();
	for (int i = 0; i < seconds * 60; i++)
	{
		while (Now() < start + i / 60.0)
			Sleep(1);
		if (player == 1 && i % 30 == 15 && i / 30 < count)
		{
			char line[128];
			strncpy(line, chatTests[order[i / 30]], sizeof(line) - 1);
			line[sizeof(line) - 1] = 0;
			Log("send %d\n", order[i / 30] + 1);
			kChat(line);
		}
		memset(buf, 0, sizeof(buf));
		buf[0] = (unsigned char)player;
		if (kPlay(buf, 5) < 0)
		{
			Log("game over at call %d\n", i);
			return;
		}
	}
}

static int WINAPI Game(char *game, int player, int players)
{
	Log("gameCallback game=%s player=%d players=%d\n", game ? game : "(null)", player, players);
	const char *chatTest = getenv("KDLLBENCH_CHATTEST");
	if (chatTest && atoi(chatTest) > 0)
	{
		ChatTest(player, atoi(chatTest));
		kEnd();
		Log("game ended\n");
		return 0;
	}
	bool ok = Phase("varying back-to-back", player, totalCalls, 0, true) &&
		Phase("constant back-to-back", player, totalCalls, 0, false) &&
		Phase("varying 60/s", player, 300, 60, true) &&
		Phase("varying back-to-back 2", player, totalCalls, 0, true);
	char msg[] = "kdllbench done";
	if (ok && kChat)
		kChat(msg);
	Phase("constant 60/s tail", player, 120, 60, false);
	kEnd();
	Log("game ended\n");
	return 0;
}

int main(int argc, char **argv)
{
	if (argc < 3)
	{
		printf("usage: kdllbench <dll> <log> [calls] [game]\n");
		return 2;
	}
	logFile = fopen(argv[2], "a");
	if (!logFile)
		return 3;
	{
		std::string t = std::string(argv[2]) + ".ticks";
		traceFile = fopen(t.c_str(), "w");
	}
	if (argc > 3)
		totalCalls = atoi(argv[3]);
	static char gameList[300];
	const char *g = argc > 4 ? argv[4] : "kdllbench";
	memset(gameList, 0, sizeof(gameList));
	strncpy(gameList, g, 250);
	LoadLibraryA(sizeof(void *) == 8 ? "kvirt64.dll" : "kvirt32.dll");   // virtual mouse for the tests
	SetDllDirectoryA(NULL);
	dll = LoadLibraryA(argv[1]);
	if (!dll)
	{
		Log("LoadLibrary %s failed %lu\n", argv[1], GetLastError());
		return 4;
	}
	kInit = (int (WINAPI *)(void))Resolve("kailleraInit", 0);
	kShutdown = (int (WINAPI *)(void))Resolve("kailleraShutdown", 0);
	kSetInfos = (int (WINAPI *)(KailleraInfos *))Resolve("kailleraSetInfos", 4);
	kSelect = (int (WINAPI *)(HWND))Resolve("kailleraSelectServerDialog", 4);
	kPlay = (int (WINAPI *)(void *, int))Resolve("kailleraModifyPlayValues", 8);
	kChat = (int (WINAPI *)(char *))Resolve("kailleraChatSend", 4);
	kEnd = (int (WINAPI *)(void))Resolve("kailleraEndGame", 0);
	kVersion = (int (WINAPI *)(char *))Resolve("kailleraGetVersion", 4);
	char ver[64] = {0};
	if (kVersion)
		kVersion(ver);
	Log("dll %s version %s, %d calls per phase\n", argv[1], ver, totalCalls);
	kInit();
	static char app[] = "FCEUXK 0.1";
	KailleraInfos infos;
	memset(&infos, 0, sizeof(infos));
	const char *appEnv = getenv("KDLLBENCH_APP");   // another application name (protocol probes)
	infos.appName = appEnv && *appEnv ? (char *)appEnv : app;
	infos.gameList = gameList;
	infos.gameCallback = Game;
	infos.chatReceivedCallback = Chat;
	infos.clientDroppedCallback = Drop;
	kSetInfos(&infos);
	kSelect(NULL);
	kShutdown();
	Log("client closed\n");
	fclose(logFile);
	return 0;
}
