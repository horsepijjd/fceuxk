// FCEUXK Kaillera protocol loopback test: 1-4 simulated players and a simulated Kaillera server
// that concatenates every player's n-th kailleraModifyPlayValues payload into the n-th result,
// delivered with a frame delay. Each player runs the real FK_KSync with a toy emulator. The server
// can start with zero ticks (EmuLinker-K) and clients can behave like n02 v0.18's DLL (60-call
// start-up window: the call-0 value is sent again and returned in every slot).
// Build: tests/fceuxk/run_kaillera_sync.sh (g++) or tests/fceuxk/run_kaillera_sync.ps1 (MSVC).

#include "../../src/fceuxk/kaillera_sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

static int failures = 0;
static int checks = 0;

static void Check(bool ok, const std::string &what)
{
	checks++;
	if (!ok)
	{
		failures++;
		printf("FAIL: %s\n", what.c_str());
	}
}

static std::string Fmt(const char *fmt, int a = 0, int b = 0)
{
	char buf[256];
	snprintf(buf, sizeof(buf), fmt, a, b);
	return buf;
}

// ---- toy emulator ------------------------------------------------------------------------------
struct ChatLine
{
	int player;
	std::string name, text;
};

class FakeCore : public FK_KSyncCore
{
public:
	std::vector<uint8_t> settings, battery;
	// FDS games: the original image (the same ROM on every peer) and the current disks, which
	// ApplyBattery rebuilds from an FKB1 type 2 (full) or type 3 (delta) blob.
	std::vector<uint8_t> fdsOriginal, fdsDisks;
	int fdsApplied;
	bool batteryForeign;
	uint64_t emu;
	uint32_t frames;
	int powerCycles, syncStartup, syncState, statesApplied;
	std::string names[9];
	std::vector<ChatLine> chats;
	std::vector<std::string> system;
	uint8_t rom[32];
	bool romKnown;
	std::vector<uint8_t> lastJoy;

	FakeCore() : fdsApplied(0), batteryForeign(false), emu(1), frames(0), powerCycles(0), syncStartup(0), syncState(0),
		statesApplied(0), romKnown(true)
	{
		memset(rom, 0x5A, sizeof(rom));
	}
	bool CaptureSettings(std::vector<uint8_t> &out) { out = settings; return true; }
	bool ApplySettings(const uint8_t *d, size_t s)
	{
		if (s != 16 || memcmp(d, "FKS\x01", 4))
			return false;
		settings.assign(d, d + s);
		return true;
	}
	bool CaptureBattery(std::vector<uint8_t> &out) { out = battery; return true; }
	bool ApplyBattery(const uint8_t *d, size_t s)
	{
		if (!fdsOriginal.empty())
		{
			// "FKB1", type, 1 block, uint32 length, block (as FK_SessionApplyBattery).
			if (s < 10 || memcmp(d, "FKB1", 4) || d[5] != 1)
				return false;
			const size_t len = d[6] | (d[7] << 8) | (d[8] << 16) | ((size_t)d[9] << 24);
			if (len != s - 10)
				return false;
			std::vector<uint8_t> disks;
			if (d[4] == 2)
				disks.assign(d + 10, d + s);
			else if (d[4] != 3 || !FK_FdsDeltaDecode(&fdsOriginal[0], (uint8_t)(fdsOriginal.size() / FK_FDS_SIDE_SIZE), d + 10, len, disks))
				return false;
			if (disks.size() != fdsOriginal.size())
				return false;
			fdsDisks.swap(disks);
			fdsApplied++;
		}
		battery.assign(d, d + s);
		batteryForeign = true;
		return true;
	}
	static uint64_t Next(uint64_t &x)
	{
		x ^= x << 13; x ^= x >> 7; x ^= x << 17;
		return x;
	}
	std::vector<uint8_t> CaptureState() const
	{
		std::vector<uint8_t> s(4 + 8 + 4 + 20000);
		memcpy(&s[0], "TOY1", 4);
		memcpy(&s[4], &emu, 8);
		memcpy(&s[12], &frames, 4);
		uint64_t x = emu | 1;
		for (size_t i = 16; i < s.size(); i++)
			s[i] = (uint8_t)Next(x);
		return s;
	}
	bool ApplyState(const uint8_t *d, size_t s)
	{
		if (s != 4 + 8 + 4 + 20000 || memcmp(d, "TOY1", 4))
			return false;
		uint64_t e;
		uint32_t f;
		memcpy(&e, d + 4, 8);
		memcpy(&f, d + 12, 4);
		uint64_t x = e | 1;
		for (size_t i = 16; i < s; i++)
		{
			if (d[i] != (uint8_t)Next(x))
				return false;
		}
		emu = e;
		frames = f;
		statesApplied++;
		return true;
	}
	void PowerCycle()
	{
		emu = 0x9E3779B97F4A7C15ull;
		for (size_t i = 0; i < settings.size(); i++)
			emu = emu * 31 + settings[i];
		frames = 0;
		powerCycles++;
	}
	bool RomHash(uint8_t sha[32]) { memcpy(sha, rom, 32); return romKnown; }
	void SetPlayerName(int p, const char *n) { if (p >= 1 && p <= 8) names[p] = n; }
	void ChatReceive(int p, const char *n, const char *m)
	{
		ChatLine l;
		l.player = p;
		l.name = n;
		l.text = m;
		chats.push_back(l);
	}
	void ChatSystem(const char *m) { system.push_back(m); }
	void Synchronized(bool startup) { if (startup) syncStartup++; else syncState++; }
	void Frame(const uint8_t joy[4])
	{
		uint64_t save = 0;   // the game reads its battery RAM
		for (size_t i = 0; i < battery.size(); i++)
			save = save * 131 + battery[i];
		emu = emu * 6364136223846793005ull + (joy[0] | (joy[1] << 8) | (joy[2] << 16) | ((uint64_t)joy[3] << 24)) + save + 1;
		frames++;
		lastJoy.assign(joy, joy + 4);
	}
};

// ---- simulated Kaillera server -------------------------------------------------------------
struct Server;

struct Client
{
	Server *server;
	int index;            // client index; players first, then spectators
	int player;           // 1-4, 0 spectator
	std::string nick;
	FakeCore core;
	FK_KSync sync;
	uint32_t calls;
	int sentChat;         // chatSend calls
	bool dropped;
	bool dll;             // n02 v0.18 start-up window
	std::vector<uint8_t> first;
	Client() : server(NULL), index(0), player(0), calls(0), sentChat(0), dropped(false), dll(false) {}
};

struct Server
{
	int players;
	int delay;
	int zeros;            // zero ticks at the start of the game
	std::vector<Client *> clients;
	std::vector<std::vector<std::vector<uint8_t> > > sends;   // [player][tick] payloads
	std::vector<int> droppedAt;                              // tick from which a player sends nothing
	struct PendingChat { int from; std::string text; };
	std::vector<PendingChat> chat;
	// Test hooks: rewrite a player's payload at a given tick; return a wrong size.
	int tamperPlayer, tamperTick;
	uint8_t tamperBytes[FK_KSYNC_PAYLOAD];
	bool badSize;
	int foreignMagicPlayer;
	uint8_t foreignMagic;

	Server() : players(0), delay(3), zeros(0), tamperPlayer(-1), tamperTick(-1), badSize(false), foreignMagicPlayer(-1),
		foreignMagic(0x91) {}

	int PlayValues(Client *c, uint8_t *values, int size)
	{
		if (size != FK_KSYNC_PAYLOAD || c->dropped)
			return -1;
		const int call = (int)c->calls++;
		if (call == 0)
			c->first.assign(values, values + size);
		const bool window = c->dll && call < 60;
		if (c->player >= 1)
		{
			std::vector<uint8_t> p(values, values + size);
			if (window)
				p = c->first;   // n02 v0.18 sends its first value again
			if (c->player - 1 == tamperPlayer && call == tamperTick)
				memcpy(&p[0], tamperBytes, size);
			if (c->player - 1 == foreignMagicPlayer)
				p[0] = foreignMagic;   // default: VirtuaNES-K style payload
			sends[c->player - 1].push_back(p);
		}
		if (call < delay)
			return 0;
		memset(values, 0, FK_KSYNC_BUFFER);
		if (window)
		{
			// ... and returns it in every slot.
			for (int p = 0; p < players; p++)
				memcpy(values + p * size, &c->first[0], size);
			return players * size;
		}
		const int tick = call - delay;
		if (tick < zeros)
			return badSize ? players * size - 1 : players * size;
		for (int p = 0; p < players; p++)
		{
			if (droppedAt[p] >= 0 && tick >= droppedAt[p])
				continue;   // zeros
			if (tick - zeros >= (int)sends[p].size())
			{
				printf("server: player %d has not sent tick %d\n", p + 1, tick);
				abort();
			}
			memcpy(values + p * size, &sends[p][tick - zeros][0], size);
		}
		return badSize ? players * size - 1 : players * size;
	}

	void DeliverChat()
	{
		std::vector<PendingChat> now;
		now.swap(chat);
		for (size_t i = 0; i < now.size(); i++)
		{
			for (size_t k = 0; k < clients.size(); k++)
			{
				if (!clients[k]->dropped)
					clients[k]->sync.HandleChat(clients[now[i].from]->nick.c_str(), now[i].text.c_str());
			}
		}
	}
};

static int PlayValuesCb(void *values, int size, void *user)
{
	Client *c = (Client *)user;
	return c->server->PlayValues(c, (uint8_t *)values, size);
}

static int ChatSendCb(const char *text, void *user)
{
	Client *c = (Client *)user;
	c->sentChat++;
	Server::PendingChat pc;
	pc.from = c->index;
	pc.text = text;
	c->server->chat.push_back(pc);
	return 0;
}

struct Game
{
	Server server;
	std::vector<Client *> clients;
	int players;

	~Game()
	{
		for (size_t i = 0; i < clients.size(); i++)
			delete clients[i];
	}

	// allowMask: players (bit p-1) that allow savestate transfers.
	void Setup(int n, int spectators, unsigned allowMask, int delay, void (*tweak)(Game &) = NULL, int zeros = 0, unsigned dllMask = 0)
	{
		players = n;
		server.players = n;
		server.delay = delay;
		server.zeros = zeros;
		server.sends.assign(n, std::vector<std::vector<uint8_t> >());
		server.droppedAt.assign(n, -1);
		for (int i = 0; i < n + spectators; i++)
		{
			Client *c = new Client;
			c->server = &server;
			c->index = i;
			c->player = i < n ? i + 1 : 0;
			c->nick = i < n ? Fmt("Name%d", i + 1) : "spectator";   // the Kaillera nick is the hello name
			// Different local settings and saves: player 1's must win.
			c->core.settings.assign(16, 0);
			memcpy(&c->core.settings[0], "FKS\x01", 4);
			for (int k = 4; k < 16; k++)
				c->core.settings[k] = (uint8_t)(i * 16 + k);
			c->core.battery.assign(8192, 0);
			for (size_t k = 0; k < c->core.battery.size(); k++)
				c->core.battery[k] = (uint8_t)((k % 97 == 0) ? (i + 1) * (k & 0xFF) : 0);
			c->core.emu = 1000 + i;   // different offline state
			c->dll = i < n && (dllMask & (1u << i)) != 0;
			clients.push_back(c);
			server.clients.push_back(c);
		}
		if (tweak)
			tweak(*this);
		for (size_t i = 0; i < clients.size(); i++)
		{
			Client *c = clients[i];
			FK_KSyncTransport t;
			t.playValues = PlayValuesCb;
			t.chatSend = ChatSendCb;
			t.user = c;
			FK_KSyncOptions o;
			o.localPlayer = c->player;
			o.playerCount = n;
			o.allowStateTransfer = c->player == 0 || (allowMask & (1u << (c->player - 1))) != 0;
			o.sendBattery = true;
			o.nickname = c->player ? Fmt("Name%d", c->player) : "";
			std::string err;
			Check(c->sync.Start(t, &c->core, o, &err), "start: " + err);
		}
	}

	// One kailleraModifyPlayValues call per client, like a frame of each emulator.
	void Round(int round)
	{
		for (size_t i = 0; i < clients.size(); i++)
		{
			Client *c = clients[i];
			if (c->dropped || !c->sync.Active())
				continue;
			uint8_t joy[4] = { 0, 0, 0, 0 };
			if (c->sync.WantsFrame())
			{
				const uint8_t pad = (uint8_t)(c->player * 37 + round * 13);
				if (c->sync.Step(pad, joy) == FK_KSync::STEP_FRAME)
					c->core.Frame(joy);
			}
			else
				c->sync.Step(0, joy);
		}
		server.DeliverChat();
	}

	bool AllPlaying() const
	{
		for (size_t i = 0; i < clients.size(); i++)
		{
			if (!clients[i]->dropped && clients[i]->sync.GetMode() != FK_KSync::MODE_PLAYING)
				return false;
		}
		return true;
	}

	bool AllEnded() const
	{
		for (size_t i = 0; i < clients.size(); i++)
		{
			if (!clients[i]->dropped && clients[i]->sync.Active())
				return false;
		}
		return true;
	}

	bool InSync() const
	{
		const Client *a = NULL;
		for (size_t i = 0; i < clients.size(); i++)
		{
			const Client *c = clients[i];
			if (c->dropped)
				continue;
			if (!a)
				a = c;
			else if (c->core.emu != a->core.emu || c->core.frames != a->core.frames)
				return false;
		}
		return true;
	}

	int RunUntilPlaying(int limit)
	{
		for (int r = 0; r < limit; r++)
		{
			Round(r);
			if (AllPlaying())
				return r + 1;
		}
		return -1;
	}
};

static void TestGame(int n, int delay, int zeros = 0, unsigned dllMask = 0)
{
	const std::string tag = Fmt("%d players, delay %d, ", n, delay) + Fmt("%d zero ticks, n02 v0.18 players 0x%x: ", zeros, dllMask);
	Game g;
	g.Setup(n, n == 2 ? 1 : 0, 0xF, delay, NULL, zeros, dllMask);

	// Startup: names, settings, battery, power cycle, movie start.
	const int rounds = g.RunUntilPlaying(4000);
	Check(rounds > 0, tag + "startup completes");
	if (rounds < 0)
		return;
	printf("%sstartup took %d ticks\n", tag.c_str(), rounds);
	const Client *p1 = g.clients[0];
	for (size_t i = 0; i < g.clients.size(); i++)
	{
		const Client *c = g.clients[i];
		const std::string who = tag + Fmt("client %d ", (int)i);
		Check(c->core.settings == p1->core.settings, who + "has player 1's settings");
		Check(c->core.battery == p1->core.battery, who + "has player 1's battery");
		Check(c->core.batteryForeign == (c->player != 1), who + "battery applied only on other players");
		Check(c->core.powerCycles == 1, who + "power-cycled once");
		Check(c->core.syncStartup == 1, who + "startup synchronized once");
		for (int p = 1; p <= n; p++)
			Check(c->core.names[p] == Fmt("Name%d", p), who + Fmt("name of player %d", p));
		Check(c->sync.StateTransfersAllowed(), who + "state transfers allowed");
		Check(c->core.chats.empty(), who + "no chat lines at startup");
	}
	Check(g.InSync(), tag + "identical state after startup");

	// Frames with every player's input.
	bool sync = true;
	for (int r = 0; r < 300; r++)
	{
		g.Round(10000 + r);
		sync = sync && g.InSync();
	}
	Check(sync && g.AllPlaying(), tag + "300 frames stay in sync");
	Check(p1->core.frames >= (uint32_t)(300 - delay), tag + "frames were emulated");
	// Each pad comes from its player: the last frame's pads match what each player sent.
	{
		bool padsOk = true;
		for (int p = 0; p < n; p++)
		{
			const std::vector<uint8_t> &joy = g.clients[0]->core.lastJoy;
			if (joy.size() != 4)
				padsOk = false;
			else
			{
				// Players send pad = player*37 + round*13; the frame is delay (+ zero ticks) rounds old.
				const uint8_t expect = (uint8_t)((p + 1) * 37 + (10000 + 299 - delay - zeros) * 13);
				if (joy[p] != expect)
					padsOk = false;
			}
		}
		Check(padsOk, tag + "pads of players 1-" + Fmt("%d", n) + " arrive in their ports");
	}

	// Chat: player n says hello; everyone else sees it once with player n's number.
	{
		Client *talker = g.clients[n - 1];
		Check(talker->sync.SendChat("hello from the last player"), tag + "chat send");
		g.Round(20000);
		g.Round(20001);
		for (size_t i = 0; i < g.clients.size(); i++)
		{
			const Client *c = g.clients[i];
			if (c == talker)
				Check(c->core.chats.empty(), tag + "own chat echo hidden");
			else
				Check(c->core.chats.size() == 1 && c->core.chats[0].player == n &&
					c->core.chats[0].text == "hello from the last player" && c->core.chats[0].name == Fmt("Name%d", n),
					tag + Fmt("client %d receives the chat line from player %d", (int)i, n));
		}
		// Snes9x++ data sentinels and other "\r\n" lines stay hidden.
		g.clients[0]->sync.HandleChat("someone", "\r\nDA0123");
		Check(g.clients[0]->core.chats.size() == (n == 1 ? 0u : 1u), tag + "Snes9x++ sentinel hidden");
		Check(!g.clients[0]->sync.SendChat("\r\nFKN3"), tag + "local sentinel-looking text refused");
		// Earlier builds' "\r\nFKN<player>" lines are hidden; a nick no hello has is shown as it is.
		g.clients[0]->sync.HandleChat("Name2", "\r\nFKN2");
		g.clients[0]->sync.HandleChat("not-a-player", "hi");
		const size_t before = n == 1 ? 0u : 1u;
		Check(g.clients[0]->core.chats.size() == before + 1 && g.clients[0]->core.chats.back().player == 0 &&
			g.clients[0]->core.chats.back().name == "not-a-player", tag + "unknown nick shown without a player number");
		for (size_t i = 0; i < g.clients.size(); i++)
			Check(g.clients[i]->sentChat == (g.clients[i] == talker ? 1 : 0), tag + Fmt("client %d sent only typed chat (no sentinel)", (int)i));
	}

	// Runtime state transfer: player 1 loads a state locally and sends it.
	{
		Client *host = g.clients[0];
		Check(host->sync.CanSendState(), tag + "player 1 may send a state");
		if (n > 1)
			Check(!g.clients[1]->sync.CanSendState(), tag + "player 2 may not send a state");
		host->core.emu = 0x123456789ull;   // the "loaded" state
		host->core.frames = 77;
		const std::vector<uint8_t> state = host->core.CaptureState();
		Check(host->sync.SendState(state), tag + "state queued");
		Check(!host->sync.SendState(state), tag + "second state refused while one is in flight");
		int r = 0;
		bool sawTransfer = false;
		for (; r < 20000; r++)
		{
			g.Round(30000 + r);
			for (size_t i = 0; i < g.clients.size(); i++)
				sawTransfer = sawTransfer || g.clients[i]->sync.GetMode() == FK_KSync::MODE_TRANSFER;
			bool done = true;
			for (size_t i = 0; i < g.clients.size(); i++)
				done = done && g.clients[i]->core.syncState == 1 && g.clients[i]->sync.GetMode() == FK_KSync::MODE_PLAYING;
			if (done)
				break;
		}
		printf("%sstate transfer of %u bytes took %d ticks (%.1f ticks per KB)\n", tag.c_str(), (unsigned)state.size(), r + 1,
			(r + 1) * 1024.0 / state.size());
		Check(sawTransfer, tag + "emulation suppressed during the transfer");
		Check(r < 20000, tag + "state transfer completes on every peer");
		for (size_t i = 0; i < g.clients.size(); i++)
			Check(g.clients[i]->core.statesApplied == 1, tag + Fmt("client %d loaded the state once", (int)i));
		Check(g.InSync(), tag + "identical state after the transfer");
		bool after = true;
		for (int k = 0; k < 100; k++)
		{
			g.Round(40000 + k);
			after = after && g.InSync();
		}
		Check(after && g.AllPlaying(), tag + "in sync 100 frames after the transfer");
		Check(host->sync.CanSendState(), tag + "player 1 may send another state");
	}

	// A player drops: its pad reads 0 and the game continues.
	if (n >= 3)
	{
		Client *gone = g.clients[n - 1];
		g.server.droppedAt[n - 1] = (int)g.clients[0]->calls - g.server.delay;
		gone->dropped = true;
		bool ok = true;
		for (int k = 0; k < 50; k++)
		{
			g.Round(50000 + k);
			ok = ok && g.InSync();
		}
		Check(ok && g.AllPlaying(), tag + "game continues after a player drops");
		Check(g.clients[0]->core.lastJoy.size() == 4 && g.clients[0]->core.lastJoy[n - 1] == 0, tag + "dropped player's pad is 0");
	}
}

static void TestVeto(int n, int vetoPlayer)
{
	const std::string tag = Fmt("%d players, player %d vetoes: ", n, vetoPlayer);
	Game g;
	g.Setup(n, 0, 0xF & ~(1u << (vetoPlayer - 1)), 2);
	Check(g.RunUntilPlaying(4000) > 0, tag + "startup completes");
	for (size_t i = 0; i < g.clients.size(); i++)
		Check(!g.clients[i]->sync.StateTransfersAllowed(), tag + Fmt("client %d: transfers off", (int)i));
	Check(!g.clients[0]->sync.CanSendState(), tag + "player 1 cannot send a state");
	Check(!g.clients[0]->sync.SendState(g.clients[0]->core.CaptureState()), tag + "state refused");

	// A rogue player 1 sends a savestate anyway: every peer ends the game at the same tick.
	uint8_t *t = g.server.tamperBytes;
	memset(t, 0, FK_KSYNC_PAYLOAD);
	t[0] = FK_KSYNC_BEGIN;
	t[2] = 2 << 6; // savestate
	t[4] = 100;    // bytes
	g.server.tamperPlayer = 0;
	g.server.tamperTick = (int)g.clients[0]->calls + 1;
	for (int r = 0; r < 20 && !g.AllEnded(); r++)
		g.Round(r);
	Check(g.AllEnded(), tag + "a vetoed savestate ends the game for everyone");
	Check(g.clients[0]->sync.EndReason().find("does not allow") != std::string::npos, tag + "end reason: " + g.clients[0]->sync.EndReason());
}

static void ChangeRom(Game &g)
{
	g.clients[1]->core.rom[3] ^= 1;
}

static void TestErrors()
{
	{
		Game g;
		g.Setup(2, 0, 0xF, 2, ChangeRom);
		g.RunUntilPlaying(500);
		Check(g.AllEnded(), "different ROM ends the game");
		Check(g.clients[0]->sync.EndReason().find("different ROM") != std::string::npos, "different ROM reason: " + g.clients[0]->sync.EndReason());
	}
	{
		Game g;
		g.Setup(2, 0, 0xF, 2);
		g.server.foreignMagicPlayer = 1;
		g.RunUntilPlaying(50);
		Check(g.AllEnded(), "a non-FCEUXK payload ends the game");
		Check(g.clients[0]->sync.EndReason().find("not running FCEUXK") != std::string::npos, "foreign payload reason: " + g.clients[0]->sync.EndReason());
	}
	{
		Game g;
		g.Setup(3, 0, 0xF, 2);
		g.server.badSize = true;
		g.RunUntilPlaying(50);
		Check(g.AllEnded(), "a wrong payload size ends the game");
	}
	{
		// An FKK2 peer (begin tick at call 0 instead of the warm-up) is named as an older version.
		Game g;
		g.Setup(2, 0, 0xF, 2);
		g.server.foreignMagicPlayer = 1;
		g.server.foreignMagic = FK_KSYNC_BEGIN;
		g.RunUntilPlaying(50);
		Check(g.AllEnded(), "an FKK2 payload ends the game");
		Check(g.clients[0]->sync.EndReason().find("FKK2") != std::string::npos, "FKK2 reason: " + g.clients[0]->sync.EndReason());
	}
	{
		// An FKK1 (64-byte FCEUXK) peer is named as an older version.
		Game g;
		g.Setup(2, 0, 0xF, 2);
		g.server.foreignMagicPlayer = 1;
		g.server.foreignMagic = FK_KSYNC_MAGIC_FKK1;
		g.RunUntilPlaying(50);
		Check(g.AllEnded(), "an FKK1 payload ends the game");
		Check(g.clients[0]->sync.EndReason().find("older FCEUXK version") != std::string::npos, "FKK1 reason: " + g.clients[0]->sync.EndReason());
	}
	// Player 2's hello in a clean game: where its begin tick is and how many data ticks follow.
	int helloAt = -1, helloTicks = 0;
	{
		Game clean;
		clean.Setup(2, 0, 0xF, 2);
		clean.RunUntilPlaying(500);
		const std::vector<std::vector<uint8_t> > &s = clean.server.sends[1];
		for (size_t k = 0; k < s.size() && helloAt < 0; k++)
		{
			if (s[k][0] == FK_KSYNC_BEGIN)
				helloAt = (int)k;
		}
		if (helloAt >= 0)
		{
			const uint8_t *b = &s[helloAt][0];
			const uint32_t size = ((uint32_t)(b[2] & 0x3F) << 16) | (b[3] << 8) | b[4];
			helloTicks = (int)((size + 4 + 4) / 5);
			Check((b[2] >> 6) == 1 && size > 40 && size < 100, "player 2's hello begin announces kind 1 and its size");
			Check(helloAt + helloTicks < (int)s.size() && s[helloAt + helloTicks][4] == 0, "last hello data tick is zero padded");
		}
		Check(helloAt > 0, "player 2's hello starts after the warm-up");
	}
	// Each case rewrites one of player 2's ticks (offset from its hello begin) and must end the game
	// on every peer with the given reason.
	struct HelloTamper { int tick; uint8_t bytes[FK_KSYNC_PAYLOAD]; const char *reason; const char *what; };
	const HelloTamper helloTampers[] = {
		{ 0, { FK_KSYNC_BEGIN, 0, 3 << 6, 0, 9 }, "unknown kind", "unknown blob kind" },
		{ 0, { FK_KSYNC_BEGIN, 0, 0 << 6, 0, 9 }, "unknown kind", "blob kind 0" },
		{ 0, { 0xDC, 0, 0, 0, 0 }, "not running FCEUXK", "unknown control byte" },
		{ 0, { FK_KSYNC_BEGIN, 0, 1 << 6, 0, 0 }, "empty transfer", "blob size 0" },
		{ 0, { FK_KSYNC_BEGIN, 0, (1 << 6) | 0x3F, 0xFF, 0xFF }, "unexpected game setup", "hello over the size limit" },
		{ 0, { FK_KSYNC_IDLE, 0, 0, 0, 1 }, "malformed", "garbage after the pad of an idle tick" },
		{ 0, { FK_KSYNC_WARMUP, 0, 3, 1, 1 }, "malformed", "a warm-up value with another player's number" },
		{ 3, { 0xAA, 0x55, 0xAA, 0x55, 0xAA }, "CRC mismatch", "corrupt blob bytes" },
		{ 2, { 0, 0, 0, 0, 0 }, "CRC mismatch", "zeros in the data (the sender left)" },
	};
	for (size_t k = 0; k < sizeof(helloTampers) / sizeof(helloTampers[0]); k++)
	{
		const HelloTamper &h = helloTampers[k];
		Game g;
		g.Setup(2, 0, 0xF, 2);
		memcpy(g.server.tamperBytes, h.bytes, FK_KSYNC_PAYLOAD);
		g.server.tamperPlayer = 1;
		g.server.tamperTick = helloAt + h.tick;
		g.RunUntilPlaying(500);
		Check(g.AllEnded() && g.clients[0]->sync.EndReason().find(h.reason) != std::string::npos &&
			g.clients[1]->sync.EndReason() == g.clients[0]->sync.EndReason(),
			std::string(h.what) + " ends the game: " + g.clients[0]->sync.EndReason());
	}
	if (helloTicks > 0)
	{
		// Non-zero padding after the CRC in the last data tick.
		std::vector<uint8_t> last;
		{
			Game clean;
			clean.Setup(2, 0, 0xF, 2);
			clean.RunUntilPlaying(500);
			last = clean.server.sends[1][helloAt + helloTicks];
		}
		Game g;
		g.Setup(2, 0, 0xF, 2);
		uint8_t *t = g.server.tamperBytes;
		memcpy(t, &last[0], FK_KSYNC_PAYLOAD);
		t[4] = 1;
		g.server.tamperPlayer = 1;
		g.server.tamperTick = helloAt + helloTicks;
		g.RunUntilPlaying(500);
		Check(g.AllEnded() && g.clients[0]->sync.EndReason().find("malformed") != std::string::npos,
			"non-zero tail padding ends the game: " + g.clients[0]->sync.EndReason());
	}
	{
		// Garbage after the pad of an idle tick, and a savestate from player 2, during play.
		for (int kind = 0; kind < 2; kind++)
		{
			Game g;
			g.Setup(2, 0, 0xF, 2);
			Check(g.RunUntilPlaying(4000) > 0, "startup before tampering");
			uint8_t *t = g.server.tamperBytes;
			memset(t, 0, FK_KSYNC_PAYLOAD);
			if (kind == 0)
			{
				t[0] = FK_KSYNC_IDLE;
				t[1] = 0x80;   // pad
				t[4] = 1;
			}
			else
			{
				t[0] = FK_KSYNC_BEGIN;
				t[2] = 2 << 6;
				t[4] = 50;
			}
			g.server.tamperPlayer = 1;
			g.server.tamperTick = (int)g.clients[1]->calls + 1;
			for (int r = 0; r < 20 && !g.AllEnded(); r++)
				g.Round(r);
			Check(g.AllEnded(), kind == 0 ? "garbage in an idle payload ends the game" : "a savestate from player 2 ends the game");
			Check(g.clients[0]->sync.EndReason().find(kind == 0 ? "malformed" : "does not allow") != std::string::npos,
				"tamper reason: " + g.clients[0]->sync.EndReason());
		}
	}
	// One small fixed size for the whole game (the simulated server refuses any other size).
	Check(FK_KSYNC_PAYLOAD == 5 && FK_KSYNC_CHUNK == 5, "payload is 5 bytes, data ticks carry 5 bytes");
	{
		// A player that is gone from the start: startup completes without it.
		Game g;
		g.Setup(3, 0, 0xF, 2);
		g.server.droppedAt[2] = 0;
		g.clients[2]->dropped = true;
		Check(g.RunUntilPlaying(2000) > 0, "startup completes without a missing player");
		Check(g.clients[1]->core.names[3].empty() && g.clients[1]->core.names[1] == "Name1", "missing player has no name");
	}
	{
		// Player 1 gone: the others cannot start.
		Game g;
		g.Setup(2, 0, 0xF, 2);
		g.server.droppedAt[0] = 0;
		g.clients[0]->dropped = true;
		g.RunUntilPlaying(2000);
		Check(!g.clients[1]->sync.Active() && g.clients[1]->sync.EndReason().find("Player 1 left") != std::string::npos,
			"missing player 1 ends the game: " + g.clients[1]->sync.EndReason());
	}
	{
		// Bad Start arguments.
		FK_KSync s;
		FakeCore core;
		FK_KSyncTransport t;
		t.playValues = PlayValuesCb;
		FK_KSyncOptions o;
		o.localPlayer = 5;
		o.playerCount = 5;
		std::string err;
		Check(!s.Start(t, &core, o, &err) && !err.empty(), "5 players refused");
		o.playerCount = 2;
		o.localPlayer = 3;
		Check(!s.Start(t, &core, o, &err), "player 3 of 2 refused");
	}
}

// ---- FDS disk delta and startup sizes --------------------------------------------------------
static void FillRandom(std::vector<uint8_t> &v, size_t from, size_t to, uint64_t seed)
{
	uint64_t x = seed | 1;
	for (size_t i = from; i < to && i < v.size(); i++)
		v[i] = (uint8_t)(FakeCore::Next(x) >> 24);
}

static void Put32(std::vector<uint8_t> &b, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		b.push_back((uint8_t)(v >> (8 * i)));
}

// FKB1 blobs as FK_SessionCaptureBattery / FK_SessionCaptureBatteryCompact build them.
static std::vector<uint8_t> Fkb1(uint8_t type, const std::vector<uint8_t> &block)
{
	std::vector<uint8_t> b;
	b.push_back('F'); b.push_back('K'); b.push_back('B'); b.push_back('1');
	b.push_back(type);
	b.push_back(1);
	Put32(b, (uint32_t)block.size());
	b.insert(b.end(), block.begin(), block.end());
	return b;
}

static std::vector<uint8_t> FdsDelta(const std::vector<uint8_t> &original, const std::vector<uint8_t> &disks)
{
	std::vector<uint8_t> d;
	FK_FdsDeltaEncode(&original[0], &disks[0], (uint8_t)(original.size() / FK_FDS_SIDE_SIZE), d);
	return d;
}

static void TestFdsDelta()
{
	const size_t two = 2 * FK_FDS_SIDE_SIZE;
	std::vector<uint8_t> original(two, 0);
	FillRandom(original, 0, two, 77);
	std::vector<uint8_t> out;

	// Unmodified: the header only (sides + CRC), decodes to the original.
	std::vector<uint8_t> d = FdsDelta(original, original);
	Check(d.size() == 5, "FDS delta of unmodified disks is 5 bytes");
	Check(FK_FdsDeltaDecode(&original[0], 2, &d[0], d.size(), out) && out == original, "unmodified delta decodes to the original");

	// Scattered changes, runs closer than the gap merged, changes at both ends of the image.
	std::vector<uint8_t> disks = original;
	disks[0] ^= 1;
	for (size_t i = 1000; i < 1300; i++) disks[i] ^= 0x5A;           // one save file
	disks[1305] ^= 1;                                                // 5 equal bytes later: same run
	disks[1400] ^= 1;                                                // far: new run
	for (size_t i = FK_FDS_SIDE_SIZE + 10; i < FK_FDS_SIDE_SIZE + 20; i++) disks[i] = (uint8_t)~original[i];
	disks[two - 1] ^= 0xFF;
	d = FdsDelta(original, disks);
	Check(FK_FdsDeltaDecode(&original[0], 2, &d[0], d.size(), out) && out == disks, "FDS delta round trip");
	Check(d.size() == 5 + 5 * 8 + 1 + 306 + 1 + 10 + 1, Fmt("FDS delta of scattered changes: 5 runs (%d bytes)", (int)d.size()));

	// Everything changed: one run of the whole image.
	std::vector<uint8_t> all(two);
	for (size_t i = 0; i < two; i++) all[i] = (uint8_t)~original[i];
	d = FdsDelta(original, all);
	Check(d.size() == 5 + 8 + two && FK_FdsDeltaDecode(&original[0], 2, &d[0], d.size(), out) && out == all,
		"FDS delta of a fully rewritten image is one run");

	// Rejected: another original image, side count, truncated or out-of-range runs.
	d = FdsDelta(original, disks);
	std::vector<uint8_t> other = original;
	other[5000] ^= 1;
	out.clear();
	Check(!FK_FdsDeltaDecode(&other[0], 2, &d[0], d.size(), out) && out.empty(), "delta on another original image rejected");
	Check(!FK_FdsDeltaDecode(&original[0], 1, &d[0], d.size(), out), "delta with another side count rejected");
	Check(!FK_FdsDeltaDecode(&original[0], 2, &d[0], d.size() - 1, out), "truncated delta rejected");
	Check(!FK_FdsDeltaDecode(&original[0], 2, &d[0], 4, out), "delta without its header rejected");
	std::vector<uint8_t> bad(d.begin(), d.begin() + 5);
	Put32(bad, (uint32_t)(two - 2));
	Put32(bad, 3);                                                   // past the end
	bad.insert(bad.end(), 3, 0xEE);
	Check(!FK_FdsDeltaDecode(&original[0], 2, &bad[0], bad.size(), out), "run past the end of the image rejected");
	bad.assign(d.begin(), d.begin() + 5);
	Put32(bad, 10);
	Put32(bad, 0);
	Check(!FK_FdsDeltaDecode(&original[0], 2, &bad[0], bad.size(), out), "empty run rejected");
	bad.assign(d.begin(), d.begin() + 5);
	Put32(bad, 100); Put32(bad, 10); bad.insert(bad.end(), 10, 1);
	Put32(bad, 105); Put32(bad, 10); bad.insert(bad.end(), 10, 2);  // overlaps the first run
	Check(!FK_FdsDeltaDecode(&original[0], 2, &bad[0], bad.size(), out), "overlapping runs rejected");
	bad.assign(d.begin(), d.begin() + 5);
	Put32(bad, 0xFFFFFFF0u); Put32(bad, 0x20);
	Check(!FK_FdsDeltaDecode(&original[0], 2, &bad[0], bad.size(), out), "run with a huge offset rejected");
	Check(!FK_FdsDeltaDecode(&original[0], 9, &d[0], d.size(), out), "9 sides rejected");
	Check(!FK_FdsDeltaDecode(&original[0], 0, &d[0], d.size(), out), "0 sides rejected");
}

struct SizeCase
{
	const char *name;
	std::vector<uint8_t> blob;          // player 1's battery blob (empty: none)
	std::vector<uint8_t> original;      // FDS: the original image
	std::vector<uint8_t> disks;         // FDS: player 1's disks
	SizeCase() : name("") {}
};
static const SizeCase *currentCase = NULL;

static void ApplySizeCase(Game &g)
{
	for (size_t i = 0; i < g.clients.size(); i++)
	{
		FakeCore &c = g.clients[i]->core;
		if (i == 0)
		{
			c.battery = currentCase->blob;
			c.fdsDisks = currentCase->disks;
		}
		else if (currentCase->blob.empty())
			c.battery.clear();   // the game has no battery
		else if (!currentCase->original.empty())
		{
			// The others played their own (different) disk save before the game.
			c.fdsDisks = currentCase->original;
			c.fdsDisks[123 + i] ^= 0x42;
		}
		c.fdsOriginal = currentCase->original;
	}
}

// Player 1's hello in a 2-player game: bytes and ticks (begin + data), checked end to end.
static bool MeasureHello(const SizeCase &sc, uint32_t *bytes, uint32_t *ticks)
{
	currentCase = &sc;
	Game g;
	g.Setup(2, 0, 0xF, 3, ApplySizeCase);
	const bool ok = g.RunUntilPlaying(400000) > 0;
	Check(ok, std::string(sc.name) + ": startup completes");
	Check(g.clients[1]->core.battery == sc.blob, std::string(sc.name) + ": player 2 has player 1's battery blob");
	if (!sc.original.empty())
		Check(g.clients[1]->core.fdsApplied == 1 && g.clients[1]->core.fdsDisks == sc.disks,
			std::string(sc.name) + ": player 2's disks are player 1's");
	Check(g.InSync(), std::string(sc.name) + ": in sync after startup");
	*bytes = 0;
	*ticks = 0;
	const std::vector<std::vector<uint8_t> > &s = g.server.sends[0];
	for (size_t k = 0; k < s.size(); k++)
	{
		if (s[k][0] == FK_KSYNC_BEGIN && (s[k][2] >> 6) == 1)
		{
			*bytes = ((uint32_t)(s[k][2] & 0x3F) << 16) | ((uint32_t)s[k][3] << 8) | s[k][4];
			*ticks = 1 + (*bytes + 4 + 4) / 5;
			break;
		}
	}
	currentCase = NULL;
	return ok && *bytes > 0;
}

static void TestStartupSizes()
{
	// Typical 8 KB save (a model): three 768-byte slots of small values (counters, flags, names),
	// the rest zero.
	std::vector<uint8_t> typical(8192, 0);
	{
		uint64_t x = 99;
		for (int slot = 0; slot < 3; slot++)
			for (size_t i = 0; i < 768; i++)
				typical[slot * 0x400 + i] = (i % 64 < 40) ? (uint8_t)(FakeCore::Next(x) % 16) : 0;
	}
	std::vector<uint8_t> random8(8192), random32(32768), random64(65536), typical32(32768, 0), typical64(65536, 0);
	FillRandom(random8, 0, random8.size(), 1);
	FillRandom(random32, 0, random32.size(), 2);
	FillRandom(random64, 0, random64.size(), 3);
	std::copy(typical.begin(), typical.end(), typical32.begin());
	std::copy(typical.begin(), typical.end(), typical64.begin());

	// FDS sides (a model): 40 KB of game files, incompressible here (real game data packs
	// somewhat), the rest of the 65500 bytes zero as on real disks. "2 KB save written": player
	// 1's disk differs in one 2 KB file.
	std::vector<SizeCase> cases;
	SizeCase c;
	c.name = "no battery"; cases.push_back(c);
	c.name = "8 KB cart, typical"; c.blob = Fkb1(1, typical); cases.push_back(c);
	c.name = "8 KB cart, incompressible"; c.blob = Fkb1(1, random8); cases.push_back(c);
	c.name = "32 KB WRAM, typical"; c.blob = Fkb1(1, typical32); cases.push_back(c);
	c.name = "32 KB WRAM, incompressible"; c.blob = Fkb1(1, random32); cases.push_back(c);
	c.name = "64 KB WRAM (MMC5), typical"; c.blob = Fkb1(1, typical64); cases.push_back(c);
	c.name = "64 KB WRAM (MMC5), incompressible"; c.blob = Fkb1(1, random64); cases.push_back(c);
	const size_t carts = cases.size();
	const char *fdsNames[2][3] = {
		{ "FDS 1 side, unmodified", "FDS 1 side, 2 KB save written", "FDS 1 side, all bytes rewritten" },
		{ "FDS 2 sides, unmodified", "FDS 2 sides, 2 KB save written", "FDS 2 sides, all bytes rewritten" } };
	std::vector<SizeCase> fdsBefore;
	for (int sides = 1; sides <= 2; sides++)
	{
		std::vector<uint8_t> original((size_t)sides * FK_FDS_SIDE_SIZE, 0);
		for (int s = 0; s < sides; s++)
			FillRandom(original, (size_t)s * FK_FDS_SIDE_SIZE, (size_t)s * FK_FDS_SIDE_SIZE + 40 * 1024, 10 + s);
		for (int mod = 0; mod < 3; mod++)
		{
			std::vector<uint8_t> disks = original;
			if (mod == 1)
				FillRandom(disks, 30000, 30000 + 2048, 55);
			else if (mod == 2)
				for (size_t i = 0; i < disks.size(); i++) disks[i] = (uint8_t)~disks[i];
			SizeCase f;
			f.name = fdsNames[sides - 1][mod];
			f.original = original;
			f.disks = disks;
			f.blob = Fkb1(3, FdsDelta(original, disks));
			cases.push_back(f);
			f.blob = Fkb1(2, disks);   // before: the full disks
			fdsBefore.push_back(f);
		}
	}
	// Measured FKK3 rates (kaillera_sync.h, Snes9x++ comparison) in ticks (calls) per second:
	// 460, 390 and 870 bytes per second at 5 bytes per tick.
	const double rates[3] = { 460.0 / 5, 390.0 / 5, 870.0 / 5 };
	printf("\nStartup: player 1's hello (name, ROM hash, settings, zlib-9 battery) in a 2-player game\n");
	printf("%-34s %7s %7s %6s %8s %8s %8s\n", "case", "raw", "hello", "ticks", "+50 LAN", "+100 LAN", "+100 Bad");
	for (size_t i = 0; i < cases.size(); i++)
	{
		for (int pass = 0; pass < 2; pass++)
		{
			if (pass == 1 && i < carts)
				break;
			const SizeCase &sc = pass == 0 ? cases[i] : fdsBefore[i - carts];
			uint32_t bytes, ticks;
			if (!MeasureHello(sc, &bytes, &ticks))
				continue;
			printf("%-34s %7u %7u %6u %7.1fs %7.1fs %7.1fs%s\n", sc.name, (unsigned)sc.blob.size(), bytes, ticks,
				ticks / rates[0], ticks / rates[1], ticks / rates[2], pass ? "  before (full disks)" : "");
			if (pass == 0 && !sc.original.empty() && i - carts != 2 && i - carts != 5)
				Check(bytes < 200 + (i - carts == 1 || i - carts == 4 ? 2200u : 0u), std::string(sc.name) + ": small hello with the delta");
		}
	}
	printf("\n");
}

int main()
{
	for (int n = 1; n <= 4; n++)
		TestGame(n, n == 4 ? 6 : 3);
	TestGame(2, 1);
	// EmuLinker-K's zero ticks and n02 v0.18 clients (alone, with native clients, all of them).
	TestGame(1, 3, 0, 1);
	TestGame(2, 1, 6, 0);
	TestGame(2, 3, 6, 2);
	TestGame(2, 7, 12, 3);
	TestGame(3, 7, 12, 5);
	TestGame(4, 17, 0, 0xF);
	TestVeto(2, 2);
	TestVeto(3, 3);
	TestVeto(4, 1);
	TestErrors();
	TestFdsDelta();
	TestStartupSizes();
	printf("%d checks, %d failures\n", checks, failures);
	printf(failures ? "KAILLERA SYNC TEST FAILED\n" : "KAILLERA SYNC TEST PASSED\n");
	return failures ? 1 : 0;
}
