// FCEUXK - Kaillera synchronization protocol (see kaillera_sync.h for the wire format).
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Follows the Snes9x++ and VirtuaNES-K Kaillera designs by the same author.
// Portable: depends only on zlib and sha256.cpp (FK_Crc32), so the loopback test can link it alone.

#include "kaillera_sync.h"
#include "session.h"     // size limits only
#include "chat.h"
#include "sha256.h"

#include <zlib.h>

#include <chrono>
#include <stdio.h>
#include <string.h>

namespace
{
enum
{
	KIND_HELLO = 1,
	KIND_STATE = 2
};

enum
{
	HELLO_ALLOW_STATE = 1,
	HELLO_SETTINGS = 2,
	HELLO_BATTERY = 4
};

const size_t kBatteryRawLimit = FK_BATTERY_SIZE_LIMIT + 6 + 4 * 255;   // FK_SessionApplyBattery's limit
const size_t kSentChatKept = 16;
const size_t kCrcSize = 4;            // CRC-32 after the blob
const uint32_t kStateLimit = FK_STATE_SIZE_LIMIT < FK_KSYNC_SIZE_MAX ? FK_STATE_SIZE_LIMIT : FK_KSYNC_SIZE_MAX;

bool ZeroFrom(const uint8_t *p, size_t from, size_t to)
{
	for (size_t i = from; i < to; i++)
	{
		if (p[i])
			return false;
	}
	return true;
}

bool ZeroFrom(const uint8_t *slot, size_t from)
{
	return ZeroFrom(slot, from, FK_KSYNC_PAYLOAD);
}

uint32_t Le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void Put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

void Append32(std::vector<uint8_t> &out, uint32_t v)
{
	uint8_t b[4];
	Put32(b, v);
	out.insert(out.end(), b, b + 4);
}

uint32_t DataTicks(uint32_t size)
{
	return (uint32_t)((size + kCrcSize + FK_KSYNC_CHUNK - 1) / FK_KSYNC_CHUNK);
}

std::string PlayerText(int index)
{
	char buf[32];
	snprintf(buf, sizeof(buf), "Player %d", index + 1);
	return buf;
}

bool IsFkk2Control(uint8_t c)
{
	return c == FK_KSYNC_IDLE || c == FK_KSYNC_BEGIN || (c & ~3) == FK_KSYNC_FKK2_DATA;
}

uint64_t NowUs()
{
	return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}
}

FK_KSync::FK_KSync()
	: core(NULL), mode(MODE_IDLE), warm(false), localReady(false), warmCounter(0), warmStartUs(0), ticks(0),
	  syncStartTick(0), syncStartUs(0), syncBytes(0), stateAllowed(false), stateInFlight(false), localRomKnown(false)
{
	memset(absent, 0, sizeof(absent));
	memset(localRom, 0, sizeof(localRom));
}

bool FK_KSync::Start(const FK_KSyncTransport &t, FK_KSyncCore *c, const FK_KSyncOptions &o, std::string *error)
{
	std::string dummy;
	std::string &err = error ? *error : dummy;
	if (!t.playValues || !c)
	{
		err = "The Kaillera client is not available.";
		return false;
	}
	if (o.playerCount < 1 || o.playerCount > FK_MAX_PLAYERS)
	{
		err = "FCEUXK supports Kaillera games with 1 to 4 players.";
		return false;
	}
	if (o.localPlayer < 0 || o.localPlayer > o.playerCount)
	{
		err = "The Kaillera client reported an invalid player number.";
		return false;
	}
	transport = t;
	core = c;
	options = o;
	mode = MODE_STARTUP;
	warm = true;
	localReady = false;
	warmCounter = 0;
	warmStartUs = NowUs();
	endReason.clear();
	ticks = 0;
	syncStartTick = 0;
	syncStartUs = 0;
	syncBytes = 0;
	lastSync = SyncStats();
	outgoing.clear();
	for (int i = 0; i < FK_KSYNC_MAX_SLOTS; i++)
	{
		incoming[i] = Incoming();
		hellos[i] = Hello();
		absent[i] = false;
		names[i].clear();
	}
	stateAllowed = false;
	stateInFlight = false;
	nickToPlayer.clear();
	sentChat.clear();
	localRomKnown = core->RomHash(localRom);
	pendingHello.clear();

	if (options.localPlayer >= 1)
	{
		// Built now (settings and battery as they are at game start), sent after the warm-up.
		pendingHello = BuildHello();
		if (pendingHello.empty())
		{
			mode = MODE_IDLE;
			warm = false;
			err = "Could not read the game's settings or battery save.";
			return false;
		}
	}
	return true;
}

std::vector<uint8_t> FK_KSync::BuildHello()
{
	std::vector<uint8_t> h;
	h.push_back('F'); h.push_back('K'); h.push_back('H'); h.push_back('1');
	h.push_back(FK_KSYNC_VERSION);
	h.push_back((uint8_t)options.localPlayer);
	std::vector<uint8_t> settings, battery;
	if (options.localPlayer == 1)
	{
		if (!core->CaptureSettings(settings) || settings.empty() || settings.size() > 255)
			return std::vector<uint8_t>();
		if (options.sendBattery && !core->CaptureBattery(battery))
			return std::vector<uint8_t>();
		if (battery.size() > kBatteryRawLimit)
			return std::vector<uint8_t>();
	}
	uint8_t flags = options.allowStateTransfer ? HELLO_ALLOW_STATE : 0;
	if (!settings.empty())
		flags |= HELLO_SETTINGS;
	if (!battery.empty())
		flags |= HELLO_BATTERY;
	h.push_back(flags);
	std::string name = options.nickname.substr(0, FK_NAME_MAX);
	h.push_back((uint8_t)name.size());
	h.insert(h.end(), name.begin(), name.end());
	if (localRomKnown)
		h.insert(h.end(), localRom, localRom + 32);
	else
		h.insert(h.end(), 32, 0);
	if (!settings.empty())
	{
		h.push_back((uint8_t)settings.size());
		h.insert(h.end(), settings.begin(), settings.end());
	}
	if (!battery.empty())
	{
		// compressBound() is missing from the old zlib bundled with the Win32 build.
		uLongf packedSize = (uLongf)(battery.size() + battery.size() / 1000 + 64);
		std::vector<uint8_t> packed(packedSize);
		if (compress2(&packed[0], &packedSize, &battery[0], (uLong)battery.size(), 9) != Z_OK)
			return std::vector<uint8_t>();
		Append32(h, (uint32_t)battery.size());
		Append32(h, (uint32_t)packedSize);
		h.insert(h.end(), packed.begin(), packed.begin() + packedSize);
	}
	if (h.size() > FK_KSYNC_HELLO_LIMIT)
		return std::vector<uint8_t>();
	return h;
}

void FK_KSync::Queue(uint8_t kind, const std::vector<uint8_t> &blob)
{
	Outgoing out;
	out.kind = kind;
	out.size = (uint32_t)blob.size();
	out.bytes = blob;
	Append32(out.bytes, FK_Crc32(0, &blob[0], blob.size()));
	out.bytes.resize((size_t)DataTicks(out.size) * FK_KSYNC_CHUNK, 0);
	out.offset = 0;
	out.begun = false;
	outgoing.push_back(out);
}

void FK_KSync::BuildSend(uint8_t *out, uint8_t pad)
{
	memset(out, 0, FK_KSYNC_PAYLOAD);
	if (warm)
	{
		out[0] = FK_KSYNC_WARMUP;
		out[2] = (uint8_t)options.localPlayer;
		out[3] = localReady ? 1 : 0;
		out[4] = warmCounter;
		warmCounter = warmCounter == 255 ? 1 : warmCounter + 1;
		return;
	}
	if (outgoing.empty())
	{
		out[0] = FK_KSYNC_IDLE;
		out[1] = pad;
		return;
	}
	Outgoing &o = outgoing.front();
	if (!o.begun)
	{
		out[0] = FK_KSYNC_BEGIN;
		out[1] = pad;
		out[2] = (uint8_t)((o.kind << 6) | ((o.size >> 16) & 0x3F));
		out[3] = (uint8_t)(o.size >> 8);
		out[4] = (uint8_t)o.size;
		o.begun = true;
		return;
	}
	// A data tick is never a frame on any peer: all five bytes are transfer data.
	memcpy(out, &o.bytes[o.offset], FK_KSYNC_CHUNK);
	o.offset += FK_KSYNC_CHUNK;
	if (o.offset >= o.bytes.size())
		outgoing.erase(outgoing.begin());
}

FK_KSync::StepResult FK_KSync::Step(uint8_t localPad, uint8_t joy[4])
{
	if (!Active())
		return STEP_ENDED;
	if (warm && NowUs() - warmStartUs > (uint64_t)FK_KSYNC_WARMUP_TIMEOUT_S * 1000000u)
	{
		End("The Kaillera game could not start: the other players' FCEUXK did not answer.");
		return STEP_ENDED;
	}
	uint8_t buf[FK_KSYNC_BUFFER];
	memset(buf, 0, sizeof(buf));
	BuildSend(buf, options.localPlayer >= 1 ? localPad : 0);
	const int received = transport.playValues(buf, FK_KSYNC_PAYLOAD, transport.user);
	if (!Active())
		return STEP_ENDED;   // ended from a callback inside the client
	if (received < 0)
	{
		End("The Kaillera game ended.");
		return STEP_ENDED;
	}
	if (received == 0)
		return STEP_WAIT;
	if (received % FK_KSYNC_PAYLOAD != 0 || received > FK_KSYNC_BUFFER)
	{
		Fail("Another player is not running a compatible FCEUXK version (Kaillera data size mismatch).");
		return STEP_ENDED;
	}
	const int slots = received / FK_KSYNC_PAYLOAD;
	if (warm)
		return WarmUp(buf, slots);
	const bool frame = mode == MODE_PLAYING;   // decided before this tick is processed
	ticks++;
	uint8_t pads[4] = { 0, 0, 0, 0 };
	for (int i = 0; i < options.playerCount; i++)
	{
		const uint8_t *slot = buf + i * FK_KSYNC_PAYLOAD;
		if (i < slots && incoming[i].active && incoming[i].left)
		{
			if (!ProcessSlot(i, slot, frame))
				return STEP_ENDED;
			continue;
		}
		if (i >= slots || slot[0] == 0)
		{
			absent[i] = true;
			incoming[i] = Incoming();
			continue;
		}
		if (slot[0] == FK_KSYNC_MAGIC_FKK1)
		{
			Fail(PlayerText(i) + " is running an older FCEUXK version (Kaillera protocol FKK1). Everyone needs the same FCEUXK version.");
			return STEP_ENDED;
		}
		if (slot[0] != FK_KSYNC_IDLE && slot[0] != FK_KSYNC_BEGIN && slot[0] != FK_KSYNC_WARMUP)
		{
			Fail(PlayerText(i) + " is not running FCEUXK (Kaillera protocol mismatch).");
			return STEP_ENDED;
		}
		if (i < 4 && slot[0] != FK_KSYNC_WARMUP)
			pads[i] = slot[1];
		if (!ProcessSlot(i, slot, frame))
			return STEP_ENDED;
	}
	if (mode == MODE_STARTUP)
	{
		bool ready = true;
		for (int i = 0; i < options.playerCount; i++)
		{
			if (!hellos[i].done && !absent[i])
				ready = false;
		}
		if (ready)
			FinishStartup();
	}
	if (!Active())
		return STEP_ENDED;
	if (frame)
	{
		memcpy(joy, pads, 4);
		return STEP_FRAME;
	}
	return STEP_SYNC;
}

// The warm-up (see kaillera_sync.h): skips the fake ticks of n02 v0.18 and the server's zero
// ticks, and ends on the same tick on every peer.
FK_KSync::StepResult FK_KSync::WarmUp(const uint8_t *buf, int slots)
{
	bool real = true, any = false, someoneReady = false, allReady = true;
	for (int i = 0; i < options.playerCount; i++)
	{
		const uint8_t *slot = buf + i * FK_KSYNC_PAYLOAD;
		if (i >= slots || slot[0] == 0)
		{
			if (i == options.localPlayer - 1)
				real = false;   // the own value is not in it yet
			if (i == 0)
				allReady = false;
			continue;
		}
		any = true;
		if (slot[0] == FK_KSYNC_WARMUP)
		{
			if (slot[1] != 0 || slot[3] > 1)
			{
				Fail(PlayerText(i) + " sent malformed Kaillera data.");
				return STEP_ENDED;
			}
			if (slot[2] != i + 1)
				real = false;   // n02 v0.18 repeats the own value in every slot
			if (i == options.localPlayer - 1 && slot[4] == 0)
				real = false;   // the own call-0 value: maybe such a fake tick
			if (slot[3])
				someoneReady = true;
			else
				allReady = false;
			continue;
		}
		// Fake ticks only hold the own (warm-up) value, so this came from another player.
		if (slot[0] == FK_KSYNC_MAGIC_FKK1)
			Fail(PlayerText(i) + " is running an older FCEUXK version (Kaillera protocol FKK1). Everyone needs the same FCEUXK version.");
		else if (IsFkk2Control(slot[0]))
			Fail(PlayerText(i) + " is running an older FCEUXK version (Kaillera protocol FKK2). Everyone needs the same FCEUXK version.");
		else
			Fail(PlayerText(i) + " is not running FCEUXK (Kaillera protocol mismatch).");
		return STEP_ENDED;
	}
	if (!real || !any)
		return STEP_SYNC;   // not counted: a fake tick or the server's zero ticks
	ticks++;
	if (!localReady)
	{
		localReady = true;
		syncStartUs = NowUs();   // startup timing starts with the first real tick
	}
	const uint8_t *host = buf;
	if (someoneReady && (slots < 1 || host[0] == 0))
	{
		Fail("Player 1 left before the game started.");
		return STEP_ENDED;
	}
	if (!allReady)
		return STEP_SYNC;
	// Every non-zero slot is ready: the warm-up ends here on every peer.
	warm = false;
	for (int i = 0; i < options.playerCount; i++)
	{
		const uint8_t *slot = buf + i * FK_KSYNC_PAYLOAD;
		absent[i] = i >= slots || slot[0] == 0;
	}
	if (options.localPlayer >= 1 && absent[options.localPlayer - 1])
	{
		End("The Kaillera game started without you (your FCEUXK joined too late).");
		return STEP_ENDED;
	}
	if (!pendingHello.empty())
	{
		Queue(KIND_HELLO, pendingHello);
		pendingHello.clear();
	}
	return STEP_SYNC;
}

bool FK_KSync::ProcessSlot(int index, const uint8_t *slot, bool frame)
{
	Incoming &in = incoming[index];
	if (in.active && in.left)
	{
		// One of the data ticks announced by the begin tick (never a frame tick).
		if (frame)
		{
			Fail(PlayerText(index) + " sent Kaillera transfer data out of order.");
			return false;
		}
		in.bytes.insert(in.bytes.end(), slot, slot + FK_KSYNC_CHUNK);
		if (--in.left)
			return true;
		const uint8_t *blob = &in.bytes[0];
		if (!ZeroFrom(blob, in.total + kCrcSize, in.bytes.size()))
		{
			Fail(PlayerText(index) + " sent a malformed Kaillera transfer.");
			return false;
		}
		if (FK_Crc32(0, blob, in.total) != Le32(blob + in.total))
		{
			Fail(PlayerText(index) + "'s Kaillera transfer is corrupt (CRC mismatch). Did the player leave?");
			return false;
		}
		std::vector<uint8_t> bytes(blob, blob + in.total);
		const uint8_t kind = in.kind;
		in = Incoming();
		return BlobComplete(index, kind, bytes);
	}
	if (slot[0] == FK_KSYNC_WARMUP)
	{
		// Values sent before the sender saw the end of the warm-up.
		if (mode != MODE_STARTUP || slot[1] != 0 || slot[2] != index + 1 || slot[3] > 1)
		{
			Fail(PlayerText(index) + " sent malformed Kaillera data.");
			return false;
		}
		return true;
	}
	if (slot[0] == FK_KSYNC_IDLE)
	{
		if (!ZeroFrom(slot, 2))
		{
			Fail(PlayerText(index) + " sent malformed Kaillera data.");
			return false;
		}
		return true;
	}
	// Begin (Step checked the control byte).
	const uint8_t kind = slot[2] >> 6;
	const uint32_t size = ((uint32_t)(slot[2] & 0x3F) << 16) | ((uint32_t)slot[3] << 8) | slot[4];
	if (kind == KIND_HELLO)
	{
		if (mode != MODE_STARTUP || hellos[index].done)
		{
			Fail(PlayerText(index) + " sent an unexpected game setup.");
			return false;
		}
		if (size > FK_KSYNC_HELLO_LIMIT)
		{
			Fail(PlayerText(index) + " sent an unexpected game setup.");
			return false;
		}
	}
	else if (kind == KIND_STATE)
	{
		if (index != 0 || mode != MODE_PLAYING || !stateAllowed || size > kStateLimit)
		{
			Fail(PlayerText(index) + " sent a savestate that this game does not allow.");
			return false;
		}
		mode = MODE_TRANSFER;   // from the next tick on, emulation waits for the state
		syncStartTick = ticks - 1;
		syncStartUs = NowUs();
		syncBytes = 0;
		if (core)
		{
			char msg[120];
			snprintf(msg, sizeof(msg), options.localPlayer == 1 ? "Kaillera: sending your savestate (%u KB) to the other players..."
				: "Kaillera: receiving player 1's savestate (%u KB)...", (unsigned)((size + 1023) / 1024));
			core->ChatSystem(msg);
		}
	}
	else
	{
		Fail(PlayerText(index) + " sent an unknown kind of Kaillera transfer.");
		return false;
	}
	if (size == 0)
	{
		Fail(PlayerText(index) + " sent an empty transfer.");
		return false;
	}
	in = Incoming();
	in.active = true;
	in.kind = kind;
	in.total = size;
	in.left = DataTicks(size);
	in.bytes.reserve((size_t)in.left * FK_KSYNC_CHUNK);
	return true;
}
bool FK_KSync::BlobComplete(int index, uint8_t kind, std::vector<uint8_t> &bytes)
{
	if (kind == KIND_HELLO)
		return ParseHello(index, bytes);
	// KIND_STATE (ProcessSlot allowed it): every peer, the sender included, loads the same bytes.
	if (!core->ApplyState(&bytes[0], bytes.size()))
	{
		Fail("Could not load player 1's savestate.");
		return false;
	}
	if (options.localPlayer == 1)
		stateInFlight = false;
	mode = MODE_PLAYING;
	lastSync = SyncStats();
	lastSync.ticks = ticks - syncStartTick;
	lastSync.seconds = (NowUs() - syncStartUs) / 1e6;
	lastSync.bytes = bytes.size();
	core->Synchronized(false);
	char msg[120];
	snprintf(msg, sizeof(msg), "Kaillera: savestate synchronized (%u KB in %.1f s).",
		(unsigned)((bytes.size() + 1023) / 1024), lastSync.seconds);
	core->ChatSystem(msg);
	return true;
}

bool FK_KSync::ParseHello(int index, const std::vector<uint8_t> &b)
{
	const std::string who = PlayerText(index);
	if (b.size() < 8 || memcmp(&b[0], "FKH1", 4))
	{
		Fail(who + " sent a malformed game setup.");
		return false;
	}
	if (b[4] != FK_KSYNC_VERSION)
	{
		char buf[160];
		snprintf(buf, sizeof(buf), "%s uses Kaillera protocol version %u; this FCEUXK uses version %u. Use the same FCEUXK version.",
			who.c_str(), (unsigned)b[4], (unsigned)FK_KSYNC_VERSION);
		Fail(buf);
		return false;
	}
	if (b[5] != index + 1)
	{
		Fail(who + " reported a different player number.");
		return false;
	}
	Hello h;
	const uint8_t flags = b[6];
	const size_t nameLen = b[7];
	size_t pos = 8;
	if ((flags & ~(HELLO_ALLOW_STATE | HELLO_SETTINGS | HELLO_BATTERY)) || nameLen > FK_NAME_MAX ||
		b.size() - pos < nameLen + 32)
	{
		Fail(who + " sent a malformed game setup.");
		return false;
	}
	h.allowState = (flags & HELLO_ALLOW_STATE) != 0;
	h.name.assign((const char *)&b[pos], nameLen);
	pos += nameLen;
	memcpy(h.rom, &b[pos], 32);
	pos += 32;
	for (int i = 0; i < 32; i++)
	{
		if (h.rom[i])
			h.hasRom = true;
	}
	if (flags & HELLO_SETTINGS)
	{
		if (b.size() - pos < 1 || b.size() - pos - 1 < b[pos])
		{
			Fail(who + " sent malformed settings.");
			return false;
		}
		const size_t n = b[pos++];
		h.settings.assign(b.begin() + pos, b.begin() + pos + n);
		pos += n;
	}
	if (flags & HELLO_BATTERY)
	{
		if (b.size() - pos < 8)
		{
			Fail(who + " sent a malformed battery save.");
			return false;
		}
		const uint32_t raw = Le32(&b[pos]);
		const uint32_t packed = Le32(&b[pos + 4]);
		pos += 8;
		if (raw == 0 || raw > kBatteryRawLimit || packed == 0 || packed > b.size() - pos)
		{
			Fail(who + " sent a malformed battery save.");
			return false;
		}
		h.hasBattery = true;
		h.battery.assign(b.begin() + pos - 8, b.begin() + pos + packed);   // keeps the two sizes
		pos += packed;
	}
	if (pos != b.size())
	{
		Fail(who + " sent a malformed game setup.");
		return false;
	}
	h.done = true;
	hellos[index] = h;
	syncBytes += b.size();
	return true;
}

void FK_KSync::FinishStartup()
{
	Hello &host = hellos[0];
	if (!host.done)
	{
		Fail("Player 1 left before the game started.");
		return;
	}
	int present = 0;
	stateAllowed = true;
	for (int i = 0; i < options.playerCount; i++)
	{
		if (!hellos[i].done)
			continue;
		present++;
		if (!hellos[i].allowState)
			stateAllowed = false;
		if (i > 0 && host.hasRom && hellos[i].hasRom && memcmp(host.rom, hellos[i].rom, 32))
		{
			Fail(PlayerText(i) + " has a different ROM than player 1. Everyone needs the same ROM file.");
			return;
		}
	}
	if (host.hasRom && localRomKnown && memcmp(host.rom, localRom, 32))
	{
		Fail("Your ROM is different from player 1's. Everyone needs the same ROM file.");
		return;
	}
	for (int i = 0; i < options.playerCount; i++)
		core->SetPlayerName(i + 1, hellos[i].done ? hellos[i].name.c_str() : "");

	if (options.localPlayer != 1 && !host.settings.empty() &&
		!core->ApplySettings(&host.settings[0], host.settings.size()))
	{
		Fail("Player 1's emulation settings are not supported by this FCEUXK version.");
		return;
	}
	core->PowerCycle();
	if (options.localPlayer != 1 && host.hasBattery)
	{
		const uint32_t raw = Le32(&host.battery[0]);
		const uint32_t packed = Le32(&host.battery[4]);
		std::vector<uint8_t> data(raw);
		uLongf outLen = raw;
		if (uncompress(&data[0], &outLen, &host.battery[8], packed) != Z_OK || outLen != raw ||
			!core->ApplyBattery(&data[0], data.size()))
		{
			Fail("Player 1's battery save does not fit this game.");
			return;
		}
	}
	mode = MODE_PLAYING;
	for (int i = 0; i < FK_KSYNC_MAX_SLOTS; i++)
	{
		names[i] = hellos[i].name;
		hellos[i] = Hello();
	}
	// Chat lines arrive with the sender's Kaillera nick; the hello name is that nick (n02.ini
	// nick= or the native client's nick), so it maps chat to player numbers. A name two players
	// share maps to nobody.
	nickToPlayer.clear();
	for (int i = 0; i < options.playerCount && i < FK_KSYNC_MAX_SLOTS; i++)
	{
		if (names[i].empty())
			continue;
		if (nickToPlayer.count(names[i]))
			nickToPlayer[names[i]] = 0;
		else
			nickToPlayer[names[i]] = i + 1;
	}
	lastSync = SyncStats();
	lastSync.startup = true;
	lastSync.ticks = ticks;
	lastSync.seconds = (NowUs() - syncStartUs) / 1e6;
	lastSync.bytes = syncBytes;
	core->Synchronized(true);
	char msg[200];
	snprintf(msg, sizeof(msg), "Kaillera: game synchronized with %d player%s in %.1f s; savestate transfers %s.",
		present, present == 1 ? "" : "s", lastSync.seconds, stateAllowed ? "allowed" : "off");
	core->ChatSystem(msg);
}

bool FK_KSync::CanSendState() const
{
	return options.localPlayer == 1 && mode == MODE_PLAYING && stateAllowed && !stateInFlight && outgoing.empty();
}

bool FK_KSync::SendState(const std::vector<uint8_t> &state)
{
	if (!CanSendState() || state.empty() || state.size() > FK_STATE_SIZE_LIMIT)
		return false;
	Queue(KIND_STATE, state);
	stateInFlight = true;
	return true;
}

void FK_KSync::HandleChat(const char *nick, const char *text)
{
	if (!Active() || !text)
		return;
	const std::string who = nick ? nick : "";
	if (text[0] == '\r' && text[1] == '\n')
	{
		// Data escapes, not chat for people: Snes9x++'s "\r\nDA..." and the "\r\nFKN<player>"
		// lines of earlier FCEUXK builds. FCEUXK no longer sends any (n02 v0.18 shows them).
		return;
	}
	int player = 0;
	std::map<std::string, int>::const_iterator it = nickToPlayer.find(who);
	if (it != nickToPlayer.end())
		player = it->second;
	if (options.localPlayer >= 1)
	{
		const bool ownNickKnown = !names[options.localPlayer - 1].empty() &&
			nickToPlayer.count(names[options.localPlayer - 1]) &&
			nickToPlayer.find(names[options.localPlayer - 1])->second == options.localPlayer;
		// The server echoes our own lines; FK_ChatSubmit already showed them.
		for (size_t i = 0; i < sentChat.size(); i++)
		{
			if (sentChat[i] == text && (player == options.localPlayer || (!ownNickKnown && player == 0)))
			{
				sentChat.erase(sentChat.begin() + i);
				return;
			}
		}
		if (player == options.localPlayer)
			return;
	}
	if (player > FK_MAX_PLAYERS)
		player = 0;
	// Peers show the name from the player's game setup (the one in the movie authors).
	const std::string shown = player >= 1 && !names[player - 1].empty() ? names[player - 1] : who;
	core->ChatReceive(player, shown.c_str(), text);
}

bool FK_KSync::SendChat(const char *text)
{
	if (!Active() || !transport.chatSend || !text || !text[0])
		return false;
	if (text[0] == '\r' && text[1] == '\n')
		return false;   // would be hidden on every peer
	if (transport.chatSend(text, transport.user) < 0)
		return false;
	sentChat.push_back(text);
	if (sentChat.size() > kSentChatKept)
		sentChat.erase(sentChat.begin());
	return true;
}

void FK_KSync::End(const std::string &reason)
{
	if (mode == MODE_IDLE || mode == MODE_ENDED)
		return;
	mode = MODE_ENDED;
	warm = false;
	endReason = reason;
	outgoing.clear();
	pendingHello.clear();
	for (int i = 0; i < FK_KSYNC_MAX_SLOTS; i++)
	{
		incoming[i] = Incoming();
		hellos[i] = Hello();
	}
	stateInFlight = false;
}

void FK_KSync::Fail(const std::string &reason)
{
	End(reason);
}

void FK_KSync::Progress(uint64_t *done, uint64_t *total, bool *sending) const
{
	uint64_t d = 0, t = 0;
	bool s = false;
	if (mode == MODE_STARTUP || mode == MODE_TRANSFER)
	{
		for (size_t i = 0; i < outgoing.size(); i++)
		{
			d += outgoing[i].offset;
			t += outgoing[i].bytes.size();
			s = true;
		}
		for (int i = 0; i < options.playerCount; i++)
		{
			if (i == options.localPlayer - 1)
				continue;
			if (incoming[i].active)
			{
				d += incoming[i].bytes.size();
				t += incoming[i].bytes.size() + (uint64_t)incoming[i].left * FK_KSYNC_CHUNK;
			}
		}
	}
	if (done) *done = d;
	if (total) *total = t;
	if (sending) *sending = s;
}

std::string FK_KSync::PlayerName(int player) const
{
	return player >= 1 && player <= FK_KSYNC_MAX_SLOTS ? names[player - 1] : std::string();
}

// ---- FDS disk delta ----------------------------------------------------------------------------
void FK_FdsDeltaEncode(const uint8_t *original, const uint8_t *current, uint8_t sides, std::vector<uint8_t> &out)
{
	const size_t total = (size_t)sides * FK_FDS_SIDE_SIZE;
	out.clear();
	out.push_back(sides);
	Append32(out, FK_Crc32(0, original, total));
	size_t i = 0;
	while (i < total)
	{
		if (original[i] == current[i])
		{
			i++;
			continue;
		}
		// A run ends after FK_FDS_DELTA_GAP equal bytes; shorter gaps cost less than a new header.
		const size_t start = i;
		size_t end = i + 1;
		for (size_t k = end; k < total && k - end < FK_FDS_DELTA_GAP; k++)
		{
			if (original[k] != current[k])
				end = k + 1;
		}
		Append32(out, (uint32_t)start);
		Append32(out, (uint32_t)(end - start));
		out.insert(out.end(), current + start, current + end);
		i = end;
	}
}

bool FK_FdsDeltaDecode(const uint8_t *original, uint8_t sides, const uint8_t *delta, size_t size, std::vector<uint8_t> &out)
{
	if (sides < 1 || sides > 8 || !original || !delta || size < 5 || delta[0] != sides)
		return false;
	const size_t total = (size_t)sides * FK_FDS_SIDE_SIZE;
	if (Le32(delta + 1) != FK_Crc32(0, original, total))
		return false;   // another disk image than player 1's
	std::vector<uint8_t> image(original, original + total);
	size_t pos = 5, prevEnd = 0;
	while (pos < size)
	{
		if (size - pos < 8)
			return false;
		const uint32_t offset = Le32(delta + pos);
		const uint32_t length = Le32(delta + pos + 4);
		pos += 8;
		if (length == 0 || offset < prevEnd || offset >= total || length > total - offset || length > size - pos)
			return false;
		memcpy(&image[offset], delta + pos, length);
		pos += length;
		prevEnd = (size_t)offset + length;
	}
	out.swap(image);
	return true;
}