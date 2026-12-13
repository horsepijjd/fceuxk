// FCEUXK - native netplay glue: connects the netplay library to FCEUX (all ports).
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Ported from VirtuaNES-K's KNet integration by the same author.

#include "netglue.h"
#include "net/rollback.h"
#include "session.h"
#include "chat.h"
#include "automovie.h"
#include "romcatalog.h"
#include "sha256.h"
#include "fsutil.h"
#include "matterbridge.h"

#include "../types.h"
#include "../fceu.h"
#include "../driver.h"
#include "../git.h"
#include "../input.h"
#include "../movie.h"
#include "../state.h"
#include "../emufile.h"

#include <zlib.h>

#include <chrono>
#include <memory>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <vector>

extern bool frameAdvanceRequested;   // fceu.cpp
extern uint8 *RAM;

using namespace fceuxk::net;

FK_NetOptions::FK_NetOptions()
	: host(true), transport(Transport::Tcp), port(kDefaultPort), inputDelay(-1), allowRomTransfer(false),
	  allowStateTransfer(true), maxPlayers(2), sameDelay(true), allowSpectators(true), allowLateJoin(false),
	  startFromState(false), rollback(false), rollbackFrames(kDefaultRollbackFrames), listGame(false),
	  directoryTls(true), spectate(false), loopbackOnly(false)
{
}

namespace
{
enum Stage { kIdle, kLobby, kStarting, kRunning };

const unsigned kTickWaitMs = 4;   // per stalled Tick; the driver keeps its UI alive in between
const int kRing = 128;

struct TestState;

struct Glue
{
	std::unique_ptr<Session> session;
	FrameController controller;
	Stage stage;
	FK_NetOptions options;
	bool host, spectator;
	int selfSlot;          // 0..3, kSpectatorSlot
	int players;
	std::string label;     // movie "comment netplay <label>"
	std::vector<std::string> authors;   // everyone who played in this game, in order of joining

	// Frame being emulated.
	uint8_t pads[4];
	bool silent;
	int skip;
	bool presented;
	uint8_t *gfx;
	int32_t *sound;
	int32_t soundSize;
	bool holdPads;         // chat prompt closed: local pad stays idle until released

	// Rollback bookkeeping that savestates do not carry.
	uint32_t lagFrame[kRing];
	unsigned lagValue[kRing];

	// Host state load through FCEUI_LoadState.
	bool userLoadActive;
	EMOVIEMODE userLoadMovieMode;
	int userLoadCounter;
	Bytes userLoadBefore;

	std::thread scan;
	volatile bool scanCancel;
	volatile bool scanDone;

	Glue()
		: stage(kIdle), host(false), spectator(false), selfSlot(-1), players(0), silent(false), skip(0),
		  presented(false), gfx(NULL), sound(NULL), soundSize(0), holdPads(false), userLoadActive(false),
		  userLoadMovieMode(MOVIEMODE_INACTIVE), userLoadCounter(0), scanCancel(false), scanDone(true)
	{
		memset(pads, 0, sizeof(pads));
		memset(lagFrame, 0xff, sizeof(lagFrame));
		memset(lagValue, 0, sizeof(lagValue));
	}
};

Glue g;
FK_NetListener listener = NULL;
void *listenerUser = NULL;
FK_NetRomLoader romLoader = NULL;
void *romLoaderUser = NULL;
std::string receivedFolder;
bool ending = false;

void Notify(FK_NetEventKind kind, const std::string &text)
{
	if (listener)
		listener(kind, text, listenerUser);
}

// ---- self-test hooks (definitions at the end) -------------------------------------------------
bool TestActive();
void TestOnPoll();
void TestOnGameStarted();
void TestOnPresented(bool silent, int32_t soundSize, bool picture);
void TestOnLobby(const LobbyInfo &lobby);
uint8_t TestPad(uint32_t frame);
void TestOnFrameRun(uint32_t frame);
void TestOnConfirmed(const ConfirmedFrame &frame);
void TestOnEnded(const std::string &reason);
void TestLog(const char *fmt, ...);

// ---- states ------------------------------------------------------------------------------------
// The movie stays hidden from the savestate code: no movie chunks, no rerecords, no timeline checks.
struct MovieHidden
{
	EMOVIEMODE saved;
	MovieHidden() : saved(movieMode) { movieMode = MOVIEMODE_INACTIVE; }
	~MovieHidden() { movieMode = saved; }
};

bool ExternalRecording()
{
	return movieMode == MOVIEMODE_RECORD;
}

// Uncompressed FCEUX savestate ("FCSX"), also valid for FK_SessionApplyState (late joiners).
bool RawSave(Bytes &out)
{
	MovieHidden hidden;
	out.clear();
	EMUFILE_MEMORY ms(&out);
	if (!FCEUSS_SaveMS(&ms, Z_NO_COMPRESSION))
		return false;
	out.resize(ms.size());
	return !out.empty();
}

bool RawLoad(const Bytes &state)
{
	if (state.size() < 16)
		return false;
	// The movie being recorded counts confirmed frames; a state's frame counter must not change it.
	const int counter = currFrameCounter;
	const bool keepCounter = ExternalRecording();
	bool ok;
	{
		MovieHidden hidden;
		EMUFILE_MEMORY ms(const_cast<Bytes *>(&state));
		ok = FCEUSS_LoadFP(&ms, SSLOADPARAM_NOBACKUP);
	}
	if (keepCounter)
		currFrameCounter = counter;
	return ok;
}

// States from the host: validated by the core (sizes, chunks) and loaded without movie handling.
bool HostLoad(const Bytes &state)
{
	const int counter = currFrameCounter;
	const bool keepCounter = ExternalRecording();
	bool ok;
	{
		MovieHidden hidden;
		ok = !state.empty() && FK_SessionApplyState(&state[0], state.size());
	}
	if (keepCounter)
		currFrameCounter = counter;
	return ok;
}

bool SaveStateCb(uint32_t frame, Bytes &state)
{
	if (!RawSave(state))
		return false;
	g.lagFrame[frame % kRing] = frame;
	g.lagValue[frame % kRing] = lagCounter;
	return true;
}

bool LoadStateCb(uint32_t frame, const Bytes &state)
{
	if (!RawLoad(state))
		return false;
	if (g.lagFrame[frame % kRing] == frame)
		lagCounter = g.lagValue[frame % kRing];
	return true;
}

bool LoadHostStateCb(uint32_t, const Bytes &state)
{
	return HostLoad(state);
}

// ---- frames ------------------------------------------------------------------------------------
void Exchanger(uint8_t, uint8_t joy[4], void *)
{
	memcpy(joy, g.pads, 4);
}

void RunFrame(uint32_t frame, const uint8_t pads[kMaxPlayers], uint8_t mask, bool silent)
{
	for (int i = 0; i < 4; i++)
		g.pads[i] = (mask & (1 << i)) ? pads[i] : 0;
	// A peer that pauses would stop everyone: online frames always run.
	EmulationPaused = 0;
	frameAdvanceRequested = false;
	uint8 *gfx = NULL;
	int32 *sound = NULL;
	int32 size = 0;
	g.silent = silent;
	FCEUI_Emulate(&gfx, &sound, &size, silent ? 2 : g.skip);
	g.silent = false;
	TestOnPresented(silent, sound ? size : 0, gfx != NULL);
	if (!silent)
	{
		g.presented = true;
		g.gfx = gfx;
		g.sound = sound;
		g.soundSize = size;
	}
	TestOnFrameRun(frame);
}

void RunSilent(uint32_t frame, const uint8_t pads[kMaxPlayers], uint8_t mask) { RunFrame(frame, pads, mask, true); }
void RunVisible(uint32_t frame, const uint8_t pads[kMaxPlayers], uint8_t mask) { RunFrame(frame, pads, mask, false); }

// A host state load at this frame: the automatic movie continues in a new file that starts from
// the host's state (the state the frame began with).
std::string JoinAuthors()
{
	std::string text;
	for (size_t i = 0; i < g.authors.size(); i++)
		text += (i ? ", " : "") + g.authors[i];
	return text;
}

// Movie authors: the players at the start and everyone who joins later (late join). Players who
// left stay listed: they played in the recorded game.
void AddAuthor(const std::string &nick)
{
	if (nick.empty())
		return;
	for (size_t i = 0; i < g.authors.size(); i++)
		if (g.authors[i] == nick)
			return;
	g.authors.push_back(nick);
	FK_AutoMovieSetAuthors(JoinAuthors());
}

void NewMovieSegment(const Bytes &state)
{
	if (!FCEUMOV_Mode(MOVIEMODE_RECORD))
		return;
	if (!FK_AutoMovieIsOwned())
	{
		FCEUI_StopMovie();
		FCEU_DispMessage("Movie stopped: the host loaded a state.", 0);
		return;
	}
	Bytes current;
	const bool haveCurrent = RawSave(current);
	if (!HostLoad(state))
		return;
	FK_AutoMovieNewSegment();
	if (haveCurrent)
		RawLoad(current);
}

void DeliverChat(const ChatLine &line)
{
	const std::string prefix = FK_MATTERBRIDGE_PREFIX;
	if (line.slot == 0 && line.text.compare(0, prefix.size(), prefix) == 0)
	{
		// Forwarded by the host from Matterbridge: "[Matterbridge] user: text".
		const size_t colon = line.text.find(": ");
		if (colon != std::string::npos)
			FK_ChatReceive(0, line.text.substr(0, colon).c_str(), line.text.substr(colon + 2).c_str());
		else
			FK_ChatReceive(0, prefix.c_str(), line.text.substr(prefix.size()).c_str());
	}
	else
		FK_ChatReceive(line.slot + 1, line.nick.c_str(), line.text.c_str());
	Notify(FK_NET_EVENT_CHAT, line.Format());
}

void Confirmed(const ConfirmedFrame &frame)
{
	if (!frame.state.empty())
		NewMovieSegment(frame.state);
	for (size_t i = 0; i < frame.chat.size(); i++)
		DeliverChat(frame.chat[i]);
	uint8 pads[4];
	for (int i = 0; i < 4; i++)
		pads[i] = (frame.activeMask & (1 << i)) ? frame.pads[i] : 0;
	FCEUMOV_AppendExternalRecord(pads);
	TestOnConfirmed(frame);
}

void CaptureSave(Bytes &save)
{
	if (!FK_SessionCaptureBattery(save))
		save.clear();
}

uint8_t LocalPad()
{
	uint8_t pad = 0;
	if (joyports[0].type == SI_GAMEPAD && joyports[0].ptr)
		pad = (uint8_t)(*(uint32 *)joyports[0].ptr & 0xFF);
	// Keys typed into the chat prompt (and Enter still held after it closes) are not game input.
	if (FK_ChatPromptActive())
		g.holdPads = true;
	else if (g.holdPads && !pad)
		g.holdPads = false;
	if (g.holdPads)
		pad = 0;
	if (TestActive())
		pad = TestPad(g.controller.NextFrame());
	return pad;
}

// ---- session hooks -----------------------------------------------------------------------------
bool UiFilter(int ui, void *)
{
	if (FK_SessionUiIsStateLoad(ui))
		return g.host && g.session && g.session->StatesAllowed();
	return FK_SessionDefaultAllowsUI(ui);
}

// Host: FCEUI_LoadState loads the file as usual; the result is sent to everyone and loaded at the
// next confirmed frame, so the host's emulator returns to its state from before the load.
bool BeforeUserLoad(void *)
{
	if (!g.host || !g.session || !g.session->StatesAllowed() || g.stage != kRunning)
		return false;
	if (!RawSave(g.userLoadBefore))
		return false;
	g.userLoadActive = true;
	g.userLoadMovieMode = movieMode;
	g.userLoadCounter = currFrameCounter;
	movieMode = MOVIEMODE_INACTIVE;
	return true;
}

void AfterUserLoad(bool ok, void *)
{
	if (!g.userLoadActive)
		return;
	g.userLoadActive = false;
	Bytes loaded;
	if (ok && !FK_SessionCaptureState(loaded))
		loaded.clear();
	RawLoad(g.userLoadBefore);
	movieMode = g.userLoadMovieMode;
	currFrameCounter = g.userLoadCounter;
	Bytes().swap(g.userLoadBefore);
	if (!ok)
		return;
	if (loaded.empty() || !g.session || !g.session->RequestStateLoad(loaded))
		FK_ChatSystem("The state could not be sent to the other players.");
	else
		FK_ChatSystem("Loading the state for every player...");
}

bool ChatSender(const char *name, const char *message, void *)
{
	if (!g.session || g.spectator || !message)
		return false;
	std::string text = message;
	const std::string prefix = FK_MATTERBRIDGE_PREFIX;
	if (g.host && name && std::string(name).compare(0, prefix.size(), prefix) == 0)
		text = std::string(name) + ": " + text;   // forwarded from Matterbridge
	g.session->SendChat(text);
	return true;
}

void SessionEndedByCore(void *)
{
	FK_NetEnd("The game was closed.");
}

// ---- ROMs --------------------------------------------------------------------------------------
bool LoadedSha(uint8_t sha[32])
{
	FK_LoadedRom rom;
	if (!FK_RomGetLoaded(&rom, false) || !rom.valid)
		return false;
	memcpy(sha, rom.entry.sha256, 32);
	return true;
}

// Transferred ROMs keep an ASCII file name so every driver's file API can open them.
std::string ReceivedName(const FK_RomEntry &entry)
{
	std::string name = FK_SanitizeFileName(entry.title);
	for (size_t i = 0; i < name.size(); i++)
	{
		const unsigned char c = (unsigned char)name[i];
		if (c < 0x20 || c > 0x7e)
			name[i] = '_';
	}
	if (name.size() > 120)
		name.resize(120);
	if (name.empty())
		name = FK_Sha256Hex(entry.sha256).substr(0, 16);
	return name + (entry.fds ? ".fds" : ".nes");
}

bool FindReceived(const uint8_t sha[32], std::string &path)
{
	if (receivedFolder.empty())
		return false;
	std::vector<FK_DirEntry> list;
	if (!FK_ListDirectory(receivedFolder, list))
		return false;
	for (size_t i = 0; i < list.size(); i++)
	{
		if (list[i].isDir || list[i].size > (uint64_t)kRomLimit + 16)
			continue;
		const std::string file = FK_PathJoin(receivedFolder, list[i].name);
		std::vector<uint8_t> bytes;
		FK_RomEntry entry;
		if (FK_RomReadFile(file, bytes) && !bytes.empty() && FK_RomHashImage(&bytes[0], bytes.size(), &entry) &&
			!memcmp(entry.sha256, sha, 32))
		{
			path = file;
			return true;
		}
	}
	return false;
}

// Network thread: the host offered a ROM this guest has not loaded.
bool FindRom(const uint8_t sha[32], std::string &path)
{
	FK_RomEntry entry;
	for (int i = 0; i < 100 && !g.scanDone && !FK_RomCatalogFind(sha, &entry); i++)
		std::this_thread::sleep_for(std::chrono::milliseconds(50));   // a scan started by FK_NetBegin
	if (FK_RomCatalogFind(sha, &entry))
	{
		path = entry.path;
		return true;
	}
	return FindReceived(sha, path);
}

bool SaveReceived(const Bytes &rom, std::string &path, std::string &error)
{
	FK_RomEntry entry;
	if (rom.empty() || !FK_RomHashImage(&rom[0], rom.size(), &entry))
	{
		error = "The transferred file is not a ROM image.";
		return false;
	}
	if (receivedFolder.empty())
	{
		error = "No folder is set for transferred ROMs.";
		return false;
	}
	FK_MakeDirectory(receivedFolder);
	path = FK_PathJoin(receivedFolder, ReceivedName(entry));
	std::vector<uint8_t> existing;
	if (FK_ReadFile(path, existing, rom.size() + 1) && existing == rom)
		return true;
	if (!FK_WriteFileAtomic(path, &rom[0], rom.size()))
	{
		error = "The transferred ROM could not be saved to " + path + ".";
		return false;
	}
	return true;
}

bool LoadRom(const std::string &path)
{
	return romLoader && romLoader(path, romLoaderUser) && GameInfo;
}

void StopScan()
{
	if (g.scan.joinable())
	{
		g.scanCancel = true;
		g.scan.join();
	}
	g.scanDone = true;
}

// ---- game start --------------------------------------------------------------------------------
void Fail(const std::string &reason)
{
	FK_NetEnd(reason.c_str());
}

void BeginGame()
{
	StartInfo info;
	if (!g.session->TakeStartInfo(info))
		return;
	g.host = info.host;
	g.spectator = info.spectator;
	g.selfSlot = info.selfSlot;
	g.players = info.players;
	TestLog("STARTED slot=%d players=%d startFrame=%u rollback=%d delay=%d\n", info.selfSlot, info.players,
		info.startFrame, info.rollback ? 1 : 0, info.spectator ? 0 : info.delay[info.selfSlot]);

	// The game: already loaded, found locally, or transferred.
	if (!info.host)
	{
		uint8_t sha[32];
		const bool loaded = LoadedSha(sha) && !memcmp(sha, info.romSha, 32);
		if (!loaded)
		{
			std::string path = info.localRomPath, error;
			if (!info.rom.empty() && !SaveReceived(info.rom, path, error))
				return Fail(error);
			if (path.empty())
				return Fail("The host's ROM is not loaded and no matching ROM was found.");
			FK_ChatSystem(("Loading " + FK_PathFileName(path)).c_str());
			if (!LoadRom(path))
				return Fail("Could not load " + path + ".");
			if (!LoadedSha(sha) || memcmp(sha, info.romSha, 32))
				return Fail("The loaded ROM does not match the host's ROM.");
			FK_RomCatalogAddLoaded();
		}
		Bytes().swap(info.rom);
	}
	if (!GameInfo)
		return Fail("No game is loaded.");

	const int localPlayer = info.spectator ? 0 : info.selfSlot + 1;
	if (!FK_SessionBegin(FK_SESSION_NATIVE, localPlayer, info.players, info.host))
		return Fail("The emulator could not start the online session.");
	g.authors.clear();
	for (int i = 0; i < kMaxPlayers; i++)
	{
		FK_SessionSetPlayerName(i + 1, info.names[i].c_str());
		AddAuthor(info.names[i]);
	}
	FK_SessionSetServerLabel(g.label.empty() ? info.hostAddress.c_str() : g.label.c_str());
	FK_SessionSetInputExchanger(Exchanger, NULL);
	FK_SessionSetUiFilter(UiFilter, NULL);
	FK_SessionSetEndedCallback(SessionEndedByCore, NULL);
	if (info.host && info.stateTransfer)
		FK_SessionSetStateLoadHooks(BeforeUserLoad, AfterUserLoad, NULL);
	FK_ChatSetSender(ChatSender, NULL);
	FK_ChatSetSenderEchoes(true);

	// Everyone starts from the same machine: player 1's settings, a power cycle with player 1's
	// RAM seed and battery data, or player 1's state (start state, late join).
	if (!info.host && !FK_SettingsApply(info.settings.empty() ? NULL : &info.settings[0], info.settings.size()))
		return Fail("The host's emulation settings are invalid.");
	const bool powerOn = info.state.empty();
	if (powerOn)
		FK_SessionPowerCycle();   // like movie playback: save RAM cleared, local battery back
	if (!info.host && !info.save.empty() && !FK_SessionApplyBattery(&info.save[0], info.save.size()))
		return Fail("The host's battery save does not fit this game.");

	FrameCallbacks cb;
	cb.saveState = SaveStateCb;
	cb.loadState = LoadStateCb;
	cb.loadHostState = LoadHostStateCb;
	cb.runSilent = RunSilent;
	cb.runVisible = RunVisible;
	cb.confirmed = Confirmed;
	if (info.host)
		cb.captureSave = CaptureSave;
	memset(g.lagFrame, 0xff, sizeof(g.lagFrame));
	g.holdPads = FK_ChatPromptActive();
	FCEUMOV_SetExternalRecording(true);
	if (!g.controller.Start(*g.session, info, cb))
		return Fail(g.controller.Error());
	// No frame ran since the power cycle: the movie starts from it (or from the start state).
	if (powerOn)
		FK_AutoMovieStartAtPowerOn();
	else
		FK_AutoMovieStart();
	g.stage = kRunning;
	if (TestActive())
		TestOnGameStarted();
	if (info.spectator)
		FK_ChatSystem("Netplay: spectating.");
	else
	{
		char text[64];
		snprintf(text, sizeof(text), "Netplay: you are player %d.", info.selfSlot + 1);
		FK_ChatSystem(text);
	}
	Notify(FK_NET_EVENT_STARTED, std::string());
}

void HandleEvent(const Event &e)
{
	switch (e.type)
	{
	case EventType::LobbyChanged:
		Notify(FK_NET_EVENT_LOBBY, std::string());
		break;
	case EventType::LobbyChat:
		FK_ChatLobby(e.text.c_str());
		Notify(FK_NET_EVENT_CHAT, e.text);
		break;
	case EventType::TrustPrompt:
		TestLog("TRUSTPROMPT %s\n", g.session->GetLobby().pendingFingerprint.c_str());
		if (listener)
			Notify(FK_NET_EVENT_TRUST, g.session->GetLobby().pendingFingerprint);
		else
			g.session->ConfirmFingerprint(false);
		break;
	case EventType::CertificateFallback:
		TestLog("CERTFALLBACK %s\n", e.text.c_str());
		FK_ChatLog(FK_CHAT_LINE_SYSTEM, e.text.c_str());
		Notify(FK_NET_EVENT_STATUS, e.text);
		break;
	case EventType::Started:
		BeginGame();
		break;
	case EventType::RosterChanged:
		if (e.slot >= 0 && e.slot < kMaxPlayers)
		{
			if (FK_SessionActive())
				FK_SessionSetPlayerName(e.slot + 1, e.text.c_str());
			AddAuthor(e.text);
			TestLog("ROSTER %d %s\n", e.slot, e.text.c_str());
			char text[128];
			if (e.text.empty())
				snprintf(text, sizeof(text), "Player %d left.", e.slot + 1);
			else
				snprintf(text, sizeof(text), "%.64s joined as player %d.", e.text.c_str(), e.slot + 1);
			FK_ChatSystem(text);
			Notify(FK_NET_EVENT_STATUS, text);
		}
		Notify(FK_NET_EVENT_LOBBY, std::string());
		break;
	case EventType::Ended:
		Fail(e.text.empty() ? std::string("The session ended.") : e.text);
		break;
	}
}
}

// ---- public API ----------------------------------------------------------------------------------
void FK_NetSetListener(FK_NetListener fn, void *user)
{
	listener = fn;
	listenerUser = user;
}

void FK_NetSetRomLoader(FK_NetRomLoader fn, void *user)
{
	romLoader = fn;
	romLoaderUser = user;
}

void FK_NetSetReceivedFolder(const std::string &folder) { receivedFolder = folder; }
std::string FK_NetGetReceivedFolder(void) { return receivedFolder; }

bool FK_NetActive(void) { return g.stage != kIdle; }
bool FK_NetInGame(void) { return g.stage == kStarting || g.stage == kRunning; }
bool FK_NetIsHost(void) { return g.stage != kIdle && g.options.host; }
Session *FK_NetSession(void) { return g.session.get(); }

LobbyInfo FK_NetLobby(void)
{
	return g.session ? g.session->GetLobby() : LobbyInfo();
}

bool FK_NetSilentFrame(void) { return g.silent; }

bool FK_NetBegin(const FK_NetOptions &options, std::string &error)
{
	error.clear();
	if (g.stage != kIdle)
	{
		error = "A netplay session is already open.";
		return false;
	}
	if (FK_SessionActive())
	{
		error = "Another online session (Kaillera) is running.";
		return false;
	}
	Setup s;
	s.host = options.host;
	s.nick = options.nick;
	if (s.nick.empty())
		s.nick = FK_GetNetplayNickname();
	if (s.nick.empty())
		s.nick = "Player";
	s.transport = options.transport;
	if (options.port < 0 || options.port > 65535 || (options.host && options.port != 0 && options.port < 1024))
	{
		error = "Enter a port between 1024 and 65535.";
		return false;
	}
	s.port = (uint16_t)options.port;
	s.inputDelay = options.inputDelay < -1 ? -1 : options.inputDelay > kMaxDelay ? kMaxDelay : options.inputDelay;
	s.allowRomTransfer = options.allowRomTransfer;
	s.allowStateTransfer = options.allowStateTransfer;
	s.encryption = options.encryption;
	s.loopbackOnly = options.loopbackOnly;
	s.directoryTrustPem = options.directoryTrustPem;
	memset(s.romSha, 0, sizeof(s.romSha));
	std::string label;
	if (options.host)
	{
		FK_LoadedRom rom;
		if (!GameInfo || !FK_RomGetLoaded(&rom, options.allowRomTransfer) || !rom.valid)
		{
			error = "Open the game to host first.";
			return false;
		}
		if (options.allowRomTransfer)
		{
			if (rom.bytes.size() > (size_t)kRomLimit)
			{
				error = "The ROM is too large to transfer; turn off ROM transfer.";
				return false;
			}
			s.rom.swap(rom.bytes);
		}
		memcpy(s.romSha, rom.entry.sha256, 32);
		s.title = rom.entry.title;
		s.maxPlayers = options.maxPlayers < 2 ? 2 : options.maxPlayers > kMaxPlayers ? kMaxPlayers : options.maxPlayers;
		s.separateDelay = !options.sameDelay;
		s.allowSpectators = options.allowSpectators;
		s.allowLateJoin = options.allowLateJoin;
		s.startFromState = options.startFromState && options.allowStateTransfer;
		s.rollback = options.rollback;
		s.rollbackFrames = options.rollbackFrames;
		s.pal = FCEUI_GetRegion() != 0;
		if (options.listGame)
		{
			if (options.directory.empty())
			{
				error = "Enter the waiting-games directory address.";
				return false;
			}
			s.directory = options.directory;
			s.directoryTls = options.directoryTls;
		}
	}
	else
	{
		if (options.address.empty())
		{
			error = "Enter the host address.";
			return false;
		}
		s.address = options.address;
		s.spectate = options.spectate;
		s.expectedFingerprint = options.expectedFingerprint;
		LoadedSha(s.romSha);
		s.findRom = FindRom;
		label = options.address;
	}

	std::unique_ptr<Session> session(new Session());
	if (!session->Begin(s))
	{
		error = session->Error();
		if (error.empty())
			error = "Netplay could not start.";
		session->Close();
		return false;
	}
	g.session.swap(session);
	g.options = options;
	g.host = options.host;
	g.spectator = !options.host && options.spectate;
	g.selfSlot = -1;
	g.stage = kLobby;
	if (options.host)
	{
		char text[64];
		snprintf(text, sizeof(text), "(host) port %u", (unsigned)g.session->GetLobby().port);
		label = text;
	}
	g.label = label;
	FK_SetNetplayNickname(s.nick.c_str());

	// Guests may need a ROM from the ROM folder; refresh the catalog while the lobby runs.
	if (!options.host)
	{
		StopScan();
		g.scanCancel = false;
		g.scanDone = false;
		try
		{
			g.scan = std::thread([]() {
				FK_RomCatalogScan(&g.scanCancel);
				g.scanDone = true;
			});
		}
		catch (...)
		{
			g.scanDone = true;
		}
	}
	{
		char text[320];
		if (options.host)
			snprintf(text, sizeof(text), "Netplay: hosting on port %u.", (unsigned)g.session->GetLobby().port);
		else
			snprintf(text, sizeof(text), "Netplay: joining %.255s.", options.address.c_str());
		FK_ChatLog(FK_CHAT_LINE_SYSTEM, text);
	}
	TestLog("BEGIN %s nick=%s\n", options.host ? "host" : (options.spectate ? "spectator" : "guest"), s.nick.c_str());
	Notify(FK_NET_EVENT_LOBBY, std::string());
	return true;
}

void FK_NetEnd(const char *reason)
{
	if (g.stage == kIdle || ending)
		return;
	ending = true;
	const std::string why = reason && *reason ? reason : "Netplay ended.";
	const bool wasGame = g.stage == kRunning || g.stage == kStarting;
	g.stage = kIdle;
	if (FK_SessionActive() && FK_SessionGetKind() == FK_SESSION_NATIVE)
	{
		FK_SessionSetEndedCallback(NULL, NULL);
		FK_SessionEnd();   // stops the automatic movie (written with every confirmed frame)
	}
	g.authors.clear();
	FK_AutoMovieSetAuthors(std::string());
	FCEUMOV_SetExternalRecording(false);
	FK_ChatSetSender(NULL, NULL);
	g.silent = false;
	if (g.session)
		g.session->Close();
	g.session.reset();
	StopScan();
	g.controller = FrameController();
	g.userLoadActive = false;
	Bytes().swap(g.userLoadBefore);
	if (wasGame || GameInfo)
		FK_ChatSystem(("Netplay: " + why).c_str());
	else
		FK_ChatLog(FK_CHAT_LINE_SYSTEM, ("Netplay: " + why).c_str());
	TestOnEnded(why);
	ending = false;
	Notify(FK_NET_EVENT_ENDED, why);
}

bool FK_NetStartGame(std::string &error)
{
	error.clear();
	if (g.stage != kLobby || !g.session || !g.options.host)
	{
		error = "Only the host can start the game from the lobby.";
		return false;
	}
	if (!g.session->CanStart())
	{
		error = "The game cannot start yet (waiting for players or a transfer).";
		return false;
	}
	uint8_t sha[32];
	const LobbyInfo lobby = g.session->GetLobby();
	(void)lobby;
	if (!GameInfo || !LoadedSha(sha))
	{
		error = "Load the hosted game again before starting.";
		return false;
	}
	StartData d;
	FK_SettingsCapture(d.settings);
	if (!FK_SessionCaptureBattery(d.save))
	{
		error = "The battery save could not be read.";
		return false;
	}
	if (g.options.startFromState && g.options.allowStateTransfer && !FK_SessionCaptureState(d.state))
	{
		error = "The current state could not be captured.";
		return false;
	}
	if (!g.session->StartGame(d))
	{
		error = g.session->Error();
		if (error.empty())
			error = "The game could not start.";
		return false;
	}
	// No frames run until every peer has the start data (the battery save must not change).
	g.stage = kStarting;
	TestLog("STARTGAME\n");
	return true;
}

void FK_NetSendChat(const std::string &text)
{
	if (!g.session || text.empty())
		return;
	if (g.stage == kRunning && FK_SessionActive())
		FK_ChatSubmit(text.c_str());
	else
		g.session->SendChat(text);
}

bool FK_NetChatWindowCanSend(void)
{
	if (g.stage != kIdle)
	{
		// Players chat in the lobby and in the game; spectators read.
		const LobbyInfo lobby = g.session ? g.session->GetLobby() : LobbyInfo();
		return g.session && lobby.selfSlot >= 0 && lobby.selfSlot < kMaxPlayers;
	}
	return FK_ChatAvailable();
}

bool FK_NetChatWindowSend(const std::string &text)
{
	if (text.find_first_not_of(' ') == std::string::npos || !FK_NetChatWindowCanSend())
		return false;
	if (g.stage != kIdle)
	{
		FK_NetSendChat(text);
		return true;
	}
	return FK_ChatSubmit(text.c_str());
}

std::string FK_NetStatusText(void)
{
	if (!g.session)
		return "Not connected.";
	const LobbyInfo l = g.session->GetLobby();
	char text[200];
	if (g.stage == kRunning)
	{
		const FK_NetStats st = FK_NetGetStats();
		if (g.spectator)
			snprintf(text, sizeof(text), "Spectating. Frame %u.", st.frame);
		else if (st.rollback)
			snprintf(text, sizeof(text), "Playing as P%d. Frame %u, %u rollbacks, %u stalls.", g.selfSlot + 1, st.frame,
				st.rollbacks, st.stalls);
		else
			snprintf(text, sizeof(text), "Playing as P%d. Frame %u, %u stalls.", g.selfSlot + 1, st.frame, st.stalls);
		return text;
	}
	if (g.stage == kStarting || l.starting || l.phase == Phase::Starting)
		return "Starting the game and transferring data...";
	switch (l.phase)
	{
	case Phase::Connecting:
		return g.options.host ? "Opening the game..." : "Connecting to the host...";
	case Phase::Lobby:
		if (l.host)
		{
			if (l.players < 2)
				snprintf(text, sizeof(text), "Waiting for a player to join on port %u...", (unsigned)l.port);
			else if (l.spectators)
				snprintf(text, sizeof(text), "%d players and %d spectators connected.", l.players, l.spectators);
			else
				snprintf(text, sizeof(text), "%d players connected. Press Start game.", l.players);
		}
		else if (l.selfSlot < 0)
			snprintf(text, sizeof(text), "Joining...");
		else if (l.selfSlot == kSpectatorSlot)
			snprintf(text, sizeof(text), "Spectating when the host starts (%s).", EncryptionName(l.encryption));
		else
			snprintf(text, sizeof(text), "Joined as P%d (encryption %s). %s", l.selfSlot + 1, EncryptionName(l.encryption),
				l.separateDelay ? "Choose a delay or leave it on Auto." : "The host sets the shared delay.");
		return text;
	case Phase::Ended:
		return l.error.empty() ? "The session ended." : l.error;
	default:
		return "Idle.";
	}
}

FK_NetStats FK_NetGetStats(void)
{
	FK_NetStats s;
	s.frame = g.controller.NextFrame();
	s.confirmed = g.controller.ConfirmedFrames();
	s.rollbacks = g.controller.Rollbacks();
	s.resimulated = g.controller.ResimulatedFrames();
	s.stalls = g.controller.Stalls();
	s.rollback = g.controller.Rollback();
	return s;
}

// The library reports lobby changes through GetLobby(); compare a summary a few times a second.
static std::string LobbySignature(const LobbyInfo &l)
{
	char head[200];
	snprintf(head, sizeof(head), "%d %d %d %d %d %d %d %d %d %d %d|", (int)l.phase, l.selfSlot, l.players, l.spectators, l.canStart ? 1 : 0,
		l.starting ? 1 : 0, (int)l.encryption, l.encryptionReady ? 1 : 0, l.separateDelay ? 1 : 0, l.forcedByPeer ? 1 : 0, (int)l.port);
	std::string s = head;
	for (int i = 0; i < kMaxPlayers; i++)
	{
		char slot[64];
		snprintf(slot, sizeof(slot), "%d %d %d %d %d ", l.slots[i].present ? 1 : 0, l.slots[i].pingMs, l.slots[i].delayChoice,
			l.slots[i].delay, l.slots[i].needsRom ? 1 : 0);
		s += slot + l.slots[i].nick + "|";
	}
	s += l.hostFingerprint + "|" + l.pendingFingerprint + "|" + l.directoryStatus + "|" + l.error;
	for (size_t i = 0; i < l.connections.size(); i++)
		s += "|" + l.connections[i].label + l.connections[i].security;
	return s;
}

void FK_NetPoll(void)
{
	TestOnPoll();
	if (!g.session || ending)
		return;
	Event e;
	for (int i = 0; i < 64 && g.session && g.session->PollEvent(e); i++)
		HandleEvent(e);
	if (!g.session || g.stage == kRunning)
		return;
	static std::chrono::steady_clock::time_point next;
	static std::string last;
	const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
	if (now < next)
		return;
	next = now + std::chrono::milliseconds(100);
	const LobbyInfo lobby = g.session->GetLobby();
	const std::string sig = LobbySignature(lobby);
	if (sig == last)
		return;
	last = sig;
	Notify(FK_NET_EVENT_LOBBY, std::string());
	TestOnLobby(lobby);
}

bool FK_NetEmulate(uint8_t **gfx, int32_t **sound, int32_t *soundSize, int skip)
{
	*gfx = NULL;
	*sound = NULL;
	*soundSize = 0;
	if (g.stage != kRunning || !GameInfo)
	{
		if (g.stage == kStarting)
			std::this_thread::sleep_for(std::chrono::milliseconds(kTickWaitMs));
		return false;
	}
	g.presented = false;
	g.skip = skip;
	const uint8_t pad = LocalPad();
	const TickResult r = g.controller.Tick(pad, kTickWaitMs);
	switch (r)
	{
	case TickResult::Ran:
		if (!g.presented)
			return false;
		*gfx = g.gfx;
		*sound = g.sound;
		*soundSize = g.soundSize;
		return true;
	case TickResult::Stalled:
		return false;
	case TickResult::Ended:
	{
		std::string why = g.session ? g.session->Error() : std::string();
		Fail(why.empty() ? "The session ended." : why);
		return false;
	}
	default:
		Fail(g.controller.Error().empty() ? "The emulator failed to run the online game." : g.controller.Error());
		return false;
	}
}
// ---- self-test ------------------------------------------------------------------------------------
// FCEUXK_NETTEST=<log>               enables the test, log file
// FCEUXK_NETTEST_ROLE=host|guest|spectator
// FCEUXK_NETTEST_ADDRESS=127.0.0.1:port (guest), FCEUXK_NETTEST_PORT (host, default 4046)
// FCEUXK_NETTEST_LOOPBACK=1|0 (default 1: 127.0.0.1 only)
// FCEUXK_NETTEST_TRANSPORT=tcp|udp, FCEUXK_NETTEST_ROLLBACK=0|1, FCEUXK_NETTEST_DELAY=-1..20
// FCEUXK_NETTEST_ENCRYPTION=none|data|all, FCEUXK_NETTEST_FORCE=0|1
// FCEUXK_NETTEST_ROM_TRANSFER=0|1, FCEUXK_NETTEST_STATE_TRANSFER=0|1, FCEUXK_NETTEST_START_STATE=0|1
// FCEUXK_NETTEST_PLAYERS (host: players to wait for, host included), FCEUXK_NETTEST_SPECTATORS
// FCEUXK_NETTEST_FRAMES (frames to check), FCEUXK_NETTEST_NICK, FCEUXK_NETTEST_STATE_LOAD=<frame>
// (host saves a state at frame 30 and loads it through FCEUI_LoadState at this frame)
// FCEUXK_NETTEST_LATE_JOIN=1 (host allows joins while playing; late guests simply start later)
// FCEUXK_NETTEST_DIRECTORY=<host[:port]>, FCEUXK_NETTEST_DIRECTORY_TLS=0|1 (host lists the game)
// FCEUXK_NETTEST_FINGERPRINT=<hex> (guest: the fingerprint from a TLS listing)
// FCEUXK_NETTEST_CERT, FCEUXK_NETTEST_KEY (host: custom PEM files), FCEUXK_NETTEST_CERT_FALLBACK=0|1
// FCEUXK_NETTEST_BEGIN=ui (the session is opened through the dialogs; the test drives the game)
// FCEUXK_NETTEST_WAV=1, FCEUXK_NETTEST_AVI=1 (Win32) record the session to netplay.wav/.avi
// Log lines: F <frame> <RAM hash> <pads> <mask> per confirmed frame, W <frame> <battery hash>
// every 60 frames, CHAT, STARTED, ROSTER, LOBBYINFO, TRUSTPROMPT, CERTFALLBACK, DONE, EXIT.
// The host ends the session 120 frames after FRAMES; every peer then closes the game (battery
// saves are written by the normal path, so the test can check which peers wrote one) and exits.
namespace
{
struct TestState
{
	bool requested, active, begun, startSent, done, savedState, loadedState, closing, endRequested, manual;
	std::string role, logPath;
	FILE *log;
	FK_NetOptions options;
	int wantPlayers, wantSpectators;
	uint32_t frames, stateLoadFrame;
	uint32_t hashFrame[kRing];
	uint32_t hashValue[kRing];
	uint32_t lastLogged;
	uint32_t startFrame;            // first frame this peer runs (late joiners start later)
	uint32_t saveFrame[kRing / 8];  // battery hash every 60 frames, taken when the frame ran
	uint32_t saveValue[kRing / 8];
	std::string lastLobbyNote;
	bool avi;
	int exitCode;
	bool wav;
	uint64_t audioSamples;
	unsigned visibleFrames, silentFrames, silentOutput;
	std::chrono::steady_clock::time_point started;
	TestState()
		: requested(false), active(false), begun(false), startSent(false), done(false), savedState(false),
		  loadedState(false), closing(false), endRequested(false), manual(false), log(NULL), wantPlayers(2), wantSpectators(0), frames(600),
		  stateLoadFrame(0), lastLogged(0), startFrame(0), avi(false), exitCode(1), wav(false), audioSamples(0),
		  visibleFrames(0), silentFrames(0), silentOutput(0)
	{
		memset(hashFrame, 0xff, sizeof(hashFrame));
		memset(hashValue, 0, sizeof(hashValue));
		memset(saveFrame, 0xff, sizeof(saveFrame));
		memset(saveValue, 0, sizeof(saveValue));
	}
};
TestState t;

std::string Env(const char *name, const char *fallback = "")
{
	const char *v = getenv(name);
	return v && *v ? std::string(v) : std::string(fallback);
}

int EnvInt(const char *name, int fallback)
{
	const std::string v = Env(name);
	return v.empty() ? fallback : atoi(v.c_str());
}

bool TestActive() { return t.active; }

void TestLog(const char *fmt, ...)
{
	if (!t.log)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(t.log, fmt, ap);
	va_end(ap);
	fflush(t.log);
}

void TestFinish(int code)
{
	if (t.closing)
		return;
	t.closing = true;
	t.exitCode = code;
#ifdef __WIN_DRIVER__
	if (t.avi)
		FCEUI_AviEnd();
#endif
	if (t.wav)
		FCEUI_EndWaveRecord();
	if (t.wav || t.avi)
		TestLog("AUDIO samples=%llu visible=%u silent=%u silentOutput=%u\n", (unsigned long long)t.audioSamples, t.visibleFrames,
			t.silentFrames, t.silentOutput);
	TestLog("EXIT %d\n", code);
	if (t.log)
		fclose(t.log);
	t.log = NULL;
	// Close the game the normal way: the battery save is written unless save prevention blocks it.
	if (GameInfo)
		FCEUI_CloseGame();
	exit(code);
}

void TestNoteLobby(const LobbyInfo &lobby);

// FCEUXK_NETTEST_WAV=1 records the session's sound to netplay.wav beside the log: it must hold
// exactly the samples of the presented frames (silent rollback frames produce none).
// FCEUXK_NETTEST_AVI=1 (Win32) records an AVI to netplay.avi beside the log the same way: one
// video frame per presented frame, the presented frames' sound only.
void TestOnGameStarted()
{
	if (!t.active)
		return;
	t.startFrame = g.controller.NextFrame();
	if (g.session)
		TestNoteLobby(g.session->GetLobby());
	if (Env("FCEUXK_NETTEST_WAV") == "1")
	{
		const std::string path = FK_PathJoin(FK_PathDirectory(t.logPath), "netplay.wav");
		t.wav = FCEUI_BeginWaveRecord(path.c_str());
		TestLog("WAV %s\n", t.wav ? path.c_str() : "failed");
	}
#ifdef __WIN_DRIVER__
	if (Env("FCEUXK_NETTEST_AVI") == "1")
	{
		const std::string path = FK_PathJoin(FK_PathDirectory(t.logPath), "netplay.avi");
		t.avi = FCEUI_AviBegin(path.c_str()) != 0;
		TestLog("AVI %s\n", t.avi ? path.c_str() : "failed");
	}
#endif
}

void TestOnPresented(bool silent, int32_t soundSize, bool picture)
{
	if (!t.active)
		return;
	if (silent)
	{
		t.silentFrames++;
		if (soundSize || picture)
			t.silentOutput++;
	}
	else
	{
		t.visibleFrames++;
		t.audioSamples += (uint64_t)(soundSize > 0 ? soundSize : 0);
	}
}

uint32_t Fnv(const uint8_t *p, size_t n, uint32_t h)
{
	for (size_t i = 0; i < n; i++)
		h = (h ^ p[i]) * 16777619u;
	return h;
}

void TestOnFrameRun(uint32_t frame)
{
	if (!t.active || !RAM)
		return;
	t.hashFrame[frame % kRing] = frame;
	t.hashValue[frame % kRing] = Fnv(RAM, 0x800, 2166136261u);
	if (frame % 60 == 0)
	{
		// The battery RAM as it is after this frame (late joiners must get the host's).
		Bytes save;
		const uint32_t slot = (frame / 60) % (kRing / 8);
		t.saveFrame[slot] = frame;
		t.saveValue[slot] = FK_SessionCaptureBattery(save) && !save.empty() ? Fnv(&save[0], save.size(), 2166136261u) : 0;
	}
}

uint8_t TestPad(uint32_t frame)
{
	// Changes every 5-12 frames, different per player.
	const uint32_t slot = (uint32_t)(g.selfSlot < 0 ? 0 : g.selfSlot);
	const uint32_t period = 5 + slot * 2 + (frame / 97) % 3;
	uint32_t x = (frame / period) * 2654435761u ^ (slot + 1) * 40503u;
	x ^= x >> 13;
	x *= 0x5bd1e995u;
	x ^= x >> 15;
	return (uint8_t)x;
}

void TestOnConfirmed(const ConfirmedFrame &frame)
{
	if (!t.active)
		return;
	const uint32_t f = frame.frame;
	const uint32_t hash = t.hashFrame[f % kRing] == f ? t.hashValue[f % kRing] : 0;
	if (f < t.frames)
		TestLog("F %u %08x %02x%02x%02x%02x %02x\n", f, hash, frame.pads[0], frame.pads[1], frame.pads[2], frame.pads[3],
			frame.activeMask);
	const uint32_t saveSlot = (f / 60) % (kRing / 8);
	if (f < t.frames && f % 60 == 0 && t.saveFrame[saveSlot] == f)
		TestLog("W %u %08x\n", f, t.saveValue[saveSlot]);
	for (size_t i = 0; i < frame.chat.size(); i++)
		TestLog("CHAT %u %s\n", f, frame.chat[i].Format().c_str());
	if (!frame.state.empty())
		TestLog("STATELOAD %u\n", f);
	t.lastLogged = f;
	if (f == 300 && g.session)
	{
		// The connection report once the game connections are in place.
		const LobbyInfo lobby = g.session->GetLobby();
		for (size_t i = 0; i < lobby.connections.size(); i++)
			TestLog("GAMECONNECTION %s %s %s\n", lobby.connections[i].label.c_str(), lobby.connections[i].transport.c_str(),
				lobby.connections[i].security.c_str());
	}
	// Chat: each player says something once.
	if (!g.spectator && g.selfSlot >= 0 && f == t.startFrame + 100u + 20u * (uint32_t)g.selfSlot)
	{
		char text[64];
		snprintf(text, sizeof(text), "hello from P%d", g.selfSlot + 1);
		FK_ChatSubmit(text);
	}
	if (g.host && t.stateLoadFrame)
	{
		if (f == 30 && !t.savedState)
		{
			t.savedState = true;
			FCEUI_SelectState(7, 0);
			FCEUI_SaveState(NULL, false);
			TestLog("SAVESTATE %u\n", f);
		}
		else if (f == t.stateLoadFrame && !t.loadedState)
		{
			t.loadedState = true;
			FCEUI_SelectState(7, 0);
			FCEUI_LoadState(NULL, false);
			TestLog("LOADSTATE requested %u\n", f);
		}
	}
	if (f + 1 == t.frames && !t.done)
	{
		t.done = true;
		const FK_NetStats st = FK_NetGetStats();
		TestLog("DONE frames=%u rollbacks=%u resimulated=%u stalls=%u\n", t.frames, st.rollbacks, st.resimulated, st.stalls);
	}
	if (g.host && f >= t.frames + 120)
		t.endRequested = true;   // not from inside the frame controller
}

// Certificate and directory facts for the test scripts, once per change.
void TestNoteLobby(const LobbyInfo &lobby)
{
	const std::string note = "fingerprint=" + (lobby.hostFingerprint.empty() ? std::string("-") : lobby.hostFingerprint) +
		" custom-failed=" + (lobby.customCertificateFailed ? "1" : "0") + " directory=" +
		(lobby.directoryStatus.empty() ? std::string("-") : lobby.directoryStatus);
	if (note != t.lastLobbyNote)
	{
		t.lastLobbyNote = note;
		TestLog("LOBBYINFO %s\n", note.c_str());
	}
}

void TestOnLobby(const LobbyInfo &lobby)
{
	if (!t.active || !t.begun)
		return;
	TestNoteLobby(lobby);
	if (t.startSent || !g.options.host)
		return;
	static std::string last;
	char state[160];
	snprintf(state, sizeof(state), "players=%d spectators=%d canStart=%d phase=%d", lobby.players, lobby.spectators, lobby.canStart ? 1 : 0, (int)lobby.phase);
	if (last != state)
	{
		last = state;
		TestLog("LOBBYSTATE %s\n", state);
	}
	if (lobby.players >= t.wantPlayers && lobby.spectators >= t.wantSpectators && lobby.canStart)
	{
		std::string error;
		TestLog("LOBBY players=%d spectators=%d encryption=%s\n", lobby.players, lobby.spectators, EncryptionName(lobby.encryption));
		for (size_t i = 0; i < lobby.connections.size(); i++)
			TestLog("CONNECTION %s %s %s\n", lobby.connections[i].label.c_str(), lobby.connections[i].transport.c_str(),
				lobby.connections[i].security.c_str());
		if (FK_NetStartGame(error))
			t.startSent = true;
		else
			TestLog("START FAILED %s\n", error.c_str());
	}
}

void TestOnEnded(const std::string &reason)
{
	if (!t.active || t.closing)
		return;
	TestLog("ENDED %s\n", reason.c_str());
	TestFinish(t.done ? 0 : 1);
}

void TestOnPoll()
{
	if (!t.requested || t.closing)
		return;
	if (!t.active)
	{
		t.active = true;
		t.started = std::chrono::steady_clock::now();
		t.log = FK_FileOpen(t.logPath, "wb");
		TestLog("FCEUXK netplay test role=%s\n", t.role.c_str());
	}
	if (!t.begun && t.manual)
	{
		// FCEUXK_NETTEST_BEGIN=ui: the session is opened through the netplay dialogs.
		if (FK_NetActive())
		{
			t.begun = true;
			TestLog("BEGIN ui %s\n", g.options.host ? "host" : (g.options.spectate ? "spectator" : "guest"));
		}
		return;
	}
	if (!t.begun)
	{
		// Hosts and guests with a ROM argument wait for the game; ROM-transfer guests start without.
		if (t.role == "host" && !GameInfo)
			return;
		if (t.role != "host" && !GameInfo && !t.options.allowRomTransfer)
			return;
		// Give the host a moment to open its port.
		if (t.role != "host" && std::chrono::steady_clock::now() - t.started < std::chrono::milliseconds(1500))
			return;
		std::string error;
		t.begun = true;
		if (!FK_NetBegin(t.options, error))
		{
			TestLog("BEGIN FAILED %s\n", error.c_str());
			TestFinish(1);
		}
		return;
	}
	if (t.endRequested)
	{
		t.endRequested = false;
		FK_NetEnd("test finished");
		return;
	}
	if (std::chrono::steady_clock::now() - t.started > std::chrono::seconds(EnvInt("FCEUXK_NETTEST_TIMEOUT", 150)))
	{
		TestLog("TIMEOUT\n");
		FK_NetEnd("test timeout");
		TestFinish(1);
	}
}
}

void FK_NetTestRequestFromEnvironment(void)
{
	t.logPath = Env("FCEUXK_NETTEST");
	if (t.logPath.empty())
		return;
	t.requested = true;
	t.role = Env("FCEUXK_NETTEST_ROLE", "host");
	FK_NetOptions &o = t.options;
	o.host = t.role == "host";
	o.spectate = t.role == "spectator";
	o.nick = Env("FCEUXK_NETTEST_NICK", o.host ? "Host" : "Guest");
	o.transport = Env("FCEUXK_NETTEST_TRANSPORT", "tcp") == "udp" ? Transport::Udp : Transport::Tcp;
	o.port = EnvInt("FCEUXK_NETTEST_PORT", kDefaultPort);
	o.address = Env("FCEUXK_NETTEST_ADDRESS", "127.0.0.1");
	o.rollback = EnvInt("FCEUXK_NETTEST_ROLLBACK", 0) != 0;
	o.rollbackFrames = EnvInt("FCEUXK_NETTEST_ROLLBACK_FRAMES", kDefaultRollbackFrames);
	o.inputDelay = EnvInt("FCEUXK_NETTEST_DELAY", -1);
	o.allowRomTransfer = EnvInt("FCEUXK_NETTEST_ROM_TRANSFER", 0) != 0;
	o.allowStateTransfer = EnvInt("FCEUXK_NETTEST_STATE_TRANSFER", 1) != 0;
	o.startFromState = EnvInt("FCEUXK_NETTEST_START_STATE", 0) != 0;
	o.maxPlayers = EnvInt("FCEUXK_NETTEST_MAX_PLAYERS", 4);
	o.allowSpectators = true;
	o.allowLateJoin = EnvInt("FCEUXK_NETTEST_LATE_JOIN", 0) != 0;
	o.directory = Env("FCEUXK_NETTEST_DIRECTORY");
	o.listGame = !o.directory.empty();
	o.directoryTls = EnvInt("FCEUXK_NETTEST_DIRECTORY_TLS", 0) != 0;
	o.expectedFingerprint = Env("FCEUXK_NETTEST_FINGERPRINT");
	o.encryption.certificateFile = Env("FCEUXK_NETTEST_CERT");
	o.encryption.privateKeyFile = Env("FCEUXK_NETTEST_KEY", o.encryption.certificateFile.c_str());
	o.encryption.fallbackToGeneratedCertificate = EnvInt("FCEUXK_NETTEST_CERT_FALLBACK", 1) != 0;
	t.manual = Env("FCEUXK_NETTEST_BEGIN") == "ui";
	// FCEUXK_NETTEST_LOOPBACK=0 listens and sends on every interface (tests between machines,
	// e.g. a Windows build and a Linux build in WSL).
	o.loopbackOnly = EnvInt("FCEUXK_NETTEST_LOOPBACK", 1) != 0;
	const std::string enc = Env("FCEUXK_NETTEST_ENCRYPTION", "none");
	o.encryption.level = enc == "all" ? Encryption::All : enc == "data" ? Encryption::Data : Encryption::None;
	o.encryption.force = EnvInt("FCEUXK_NETTEST_FORCE", 0) != 0;
	t.wantPlayers = EnvInt("FCEUXK_NETTEST_PLAYERS", 2);
	t.wantSpectators = EnvInt("FCEUXK_NETTEST_SPECTATORS", 0);
	t.frames = (uint32_t)EnvInt("FCEUXK_NETTEST_FRAMES", 600);
	t.stateLoadFrame = (uint32_t)EnvInt("FCEUXK_NETTEST_STATE_LOAD", 0);
}
