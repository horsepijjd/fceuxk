// FCEUXK Kaillera protocol loopback test: 1-4 simulated players and a simulated Kaillera server
// that concatenates every player's n-th kailleraModifyPlayValues payload into the n-th result,
// delivered with a frame delay. Each player runs the real FK_KSync with a toy emulator.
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

	FakeCore() : batteryForeign(false), emu(1), frames(0), powerCycles(0), syncStartup(0), syncState(0),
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
	bool dropped;
	Client() : server(NULL), index(0), player(0), calls(0), dropped(false) {}
};

struct Server
{
	int players;
	int delay;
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

	Server() : players(0), delay(3), tamperPlayer(-1), tamperTick(-1), badSize(false), foreignMagicPlayer(-1),
		foreignMagic(0x91) {}

	int PlayValues(Client *c, uint8_t *values, int size)
	{
		if (size != FK_KSYNC_PAYLOAD || c->dropped)
			return -1;
		const int call = (int)c->calls++;
		if (c->player >= 1)
		{
			std::vector<uint8_t> p(values, values + size);
			if (c->player - 1 == tamperPlayer && call == tamperTick)
				memcpy(&p[0], tamperBytes, size);
			if (c->player - 1 == foreignMagicPlayer)
				p[0] = foreignMagic;   // default: VirtuaNES-K style payload
			sends[c->player - 1].push_back(p);
		}
		if (call < delay)
			return 0;
		const int tick = call - delay;
		memset(values, 0, FK_KSYNC_BUFFER);
		for (int p = 0; p < players; p++)
		{
			if (droppedAt[p] >= 0 && tick >= droppedAt[p])
				continue;   // zeros
			if (tick >= (int)sends[p].size())
			{
				printf("server: player %d has not sent tick %d\n", p + 1, tick);
				abort();
			}
			memcpy(values + p * size, &sends[p][tick][0], size);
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
	void Setup(int n, int spectators, unsigned allowMask, int delay, void (*tweak)(Game &) = NULL)
	{
		players = n;
		server.players = n;
		server.delay = delay;
		server.sends.assign(n, std::vector<std::vector<uint8_t> >());
		server.droppedAt.assign(n, -1);
		for (int i = 0; i < n + spectators; i++)
		{
			Client *c = new Client;
			c->server = &server;
			c->index = i;
			c->player = i < n ? i + 1 : 0;
			c->nick = i < n ? Fmt("kaillera-nick-%d", i + 1) : "spectator";
			// Different local settings and saves: player 1's must win.
			c->core.settings.assign(16, 0);
			memcpy(&c->core.settings[0], "FKS\x01", 4);
			for (int k = 4; k < 16; k++)
				c->core.settings[k] = (uint8_t)(i * 16 + k);
			c->core.battery.assign(8192, 0);
			for (size_t k = 0; k < c->core.battery.size(); k++)
				c->core.battery[k] = (uint8_t)((k % 97 == 0) ? (i + 1) * (k & 0xFF) : 0);
			c->core.emu = 1000 + i;   // different offline state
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

static void TestGame(int n, int delay)
{
	const std::string tag = Fmt("%d players, delay %d: ", n, delay);
	Game g;
	g.Setup(n, n == 2 ? 1 : 0, 0xF, delay);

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
		Check(c->core.chats.empty(), who + "sentinels are hidden");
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
				// Players send pad = player*37 + round*13; the frame is delay rounds old.
				const uint8_t expect = (uint8_t)((p + 1) * 37 + (10000 + 299 - delay) * 13);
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
	t[2] = 2;      // savestate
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
		// Out-of-order data from player 2: its hello's first data chunk has index 1, not 0.
		Game g;
		g.Setup(2, 0, 0xF, 2);
		uint8_t *t = g.server.tamperBytes;
		memset(t, 0, FK_KSYNC_PAYLOAD);
		t[0] = FK_KSYNC_DATA | 1;
		t[1] = 0x11;
		g.server.tamperPlayer = 1;
		g.server.tamperTick = 1;
		g.RunUntilPlaying(50);
		Check(g.AllEnded(), "out-of-order transfer data ends the game");
		Check(g.clients[0]->sync.EndReason().find("out of order") != std::string::npos, "out-of-order reason: " + g.clients[0]->sync.EndReason());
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
	// Player 2's hello: tick 0 begin, tick 1 the size chunk, tick 2.. the blob. Each case rewrites
	// one of its ticks and must end the game on every peer with the given reason.
	struct HelloTamper { int tick; uint8_t bytes[FK_KSYNC_PAYLOAD]; const char *reason; const char *what; };
	static const HelloTamper helloTampers[] = {
		{ 0, { FK_KSYNC_BEGIN, 0, 1, 0, 7 }, "malformed", "non-zero begin padding" },
		{ 0, { FK_KSYNC_BEGIN, 0, 9, 0, 0 }, "unknown kind", "unknown blob kind" },
		{ 0, { 0xDC, 0, 0, 0, 0 }, "not running FCEUXK", "unknown control byte" },
		{ 1, { FK_KSYNC_DATA, 0, 0, 0, 0 }, "empty transfer", "blob size 0" },
		{ 1, { FK_KSYNC_DATA, 0xFF, 0xFF, 0xFF, 0xFF }, "unexpected game setup", "hello over the size limit" },
		{ 3, { FK_KSYNC_DATA | 2, 0xAA, 0x55, 0xAA, 0x55 }, "CRC mismatch", "corrupt blob byte" },
		{ 2, { FK_KSYNC_BEGIN, 0, 1, 0, 0 }, "before finishing", "second begin during a transfer" },
	};
	for (size_t k = 0; k < sizeof(helloTampers) / sizeof(helloTampers[0]); k++)
	{
		const HelloTamper &h = helloTampers[k];
		Game g;
		g.Setup(2, 0, 0xF, 2);
		memcpy(g.server.tamperBytes, h.bytes, FK_KSYNC_PAYLOAD);
		g.server.tamperPlayer = 1;
		g.server.tamperTick = h.tick;
		g.RunUntilPlaying(500);
		Check(g.AllEnded() && g.clients[0]->sync.EndReason().find(h.reason) != std::string::npos &&
			g.clients[1]->sync.EndReason() == g.clients[0]->sync.EndReason(),
			std::string(h.what) + " ends the game: " + g.clients[0]->sync.EndReason());
	}
	{
		// Non-zero padding in the last chunk of a blob: player 2's hello is 45 bytes, framed 53,
		// so its 14th chunk (tick 14) carries 1 byte and 3 bytes of padding.
		std::vector<uint8_t> last;
		{
			Game clean;
			clean.Setup(2, 0, 0xF, 2);
			clean.RunUntilPlaying(15);
			if (clean.server.sends[1].size() > 14)
				last = clean.server.sends[1][14];
			else
				last.assign(FK_KSYNC_PAYLOAD, 0xFF);
		}
		Game g;
		g.Setup(2, 0, 0xF, 2);
		Check(last[0] == (FK_KSYNC_DATA | (13 & 3)) && last[2] == 0 && last[3] == 0 && last[4] == 0, "last hello chunk is zero padded");
		uint8_t *t = g.server.tamperBytes;
		memcpy(t, &last[0], FK_KSYNC_PAYLOAD);
		t[4] = 1;
		g.server.tamperPlayer = 1;
		g.server.tamperTick = 14;
		g.RunUntilPlaying(500);
		Check(g.AllEnded() && g.clients[0]->sync.EndReason().find("malformed") != std::string::npos,
			"non-zero tail padding ends the game: " + g.clients[0]->sync.EndReason());
	}
	{
		// Garbage after the pad of an idle tick, and a data tick that would be a frame.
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
				t[0] = FK_KSYNC_DATA;
			g.server.tamperPlayer = 1;
			g.server.tamperTick = (int)g.clients[1]->calls + 1;
			for (int r = 0; r < 20 && !g.AllEnded(); r++)
				g.Round(r);
			Check(g.AllEnded(), kind == 0 ? "garbage in an idle payload ends the game" : "transfer data on a frame tick ends the game");
			Check(g.clients[0]->sync.EndReason().find(kind == 0 ? "malformed" : "out of order") != std::string::npos,
				"tamper reason: " + g.clients[0]->sync.EndReason());
		}
	}
	// One small fixed size for the whole game (the simulated server refuses any other size).
	Check(FK_KSYNC_PAYLOAD == 5 && FK_KSYNC_CHUNK == 4, "payload is 5 bytes with 4-byte chunks");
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

int main()
{
	for (int n = 1; n <= 4; n++)
		TestGame(n, n == 4 ? 6 : 3);
	TestGame(2, 1);
	TestVeto(2, 2);
	TestVeto(3, 3);
	TestVeto(4, 1);
	TestErrors();
	printf("%d checks, %d failures\n", checks, failures);
	printf(failures ? "KAILLERA SYNC TEST FAILED\n" : "KAILLERA SYNC TEST PASSED\n");
	return failures ? 1 : 0;
}
