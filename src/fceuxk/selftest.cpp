// FCEUXK - in-emulator self-test of the core modules.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).

#include "selftest.h"
#include "session.h"
#include "chat.h"
#include "automovie.h"
#include "romcatalog.h"
#include "romdb.h"
#include "sha256.h"
#include "fsutil.h"
#include "matterbridge.h"

#include "../types.h"
#include "../fceu.h"
#include "../driver.h"
#include "../git.h"
#include "../cart.h"
#include "../movie.h"
#include "../video.h"
#include "../drawing.h"
#include "../input.h"

#include <chrono>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>

extern uint8 joy[4];
extern uint8 *RAM;
extern bool movieSubtitles;
extern int pal_emulation;
extern int RAMInitOption, RAMInitSeed;
extern int frame_display, rerecord_display, input_display;

namespace
{
std::string logPath;
bool pending = false;
bool running = false;
FILE *logFile = NULL;
int failures = 0;
int checks = 0;

void Log(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	if (logFile)
	{
		vfprintf(logFile, fmt, ap);
		fflush(logFile);
	}
	va_end(ap);
}

void Check(bool ok, const char *what)
{
	checks++;
	if (!ok)
		failures++;
	Log("%s: %s\n", ok ? "PASS" : "FAIL", what);
}

void RunFrames(int n)
{
	uint8 *gfx = NULL;
	int32 *sound = NULL;
	int32 ssize = 0;
	FCEUI_SetEmulationPaused(0);
	for (int i = 0; i < n && GameInfo; i++)
		FCEUI_Emulate(&gfx, &sound, &ssize, 0);
}

std::string ReadText(const std::string &path)
{
	std::vector<uint8_t> data;
	FK_ReadFile(path, data, 64u * 1024u * 1024u);
	return std::string(data.begin(), data.end());
}

bool Contains(const std::string &text, const std::string &what)
{
	return text.find(what) != std::string::npos;
}

std::string Env(const char *name)
{
	const char *v = getenv(name);
	return v ? std::string(v) : std::string();
}

std::vector<uint8_t> Blob(uint8_t flags, uint8_t region, uint8_t ram, uint8_t dips, int post, int vbl, uint32_t seed)
{
	uint8_t b[FK_SETTINGS_BLOB_SIZE] = { 'F', 'K', 'S', 1, flags, region, ram, dips,
		(uint8_t)post, (uint8_t)(post >> 8), (uint8_t)vbl, (uint8_t)(vbl >> 8),
		(uint8_t)seed, (uint8_t)(seed >> 8), (uint8_t)(seed >> 16), (uint8_t)(seed >> 24) };
	return std::vector<uint8_t>(b, b + sizeof(b));
}
void TestIdentity()
{
	Check(FK_RomDbCount() > 7000, "romdb loaded from the executable");
	uint8_t smb[32];
	FK_Sha256FromHex("0b3d9e1f01ed1668205bab34d6c82b0e281456e137352e4f36a9b2cfa3b66dea", smb);
	const char *name = FK_RomDbLookup(smb);
	Check(name && !strcmp(name, "Super Mario Bros. (World)"), "romdb lookup in the executable");

	FK_LoadedRom rom;
	Check(FK_RomGetLoaded(&rom, true) && rom.valid && !rom.bytes.empty(), "loaded ROM identity and bytes");
	FK_RomEntry again;
	Check(FK_RomHashImage(&rom.bytes[0], rom.bytes.size(), &again) && !memcmp(again.sha256, rom.entry.sha256, 32),
		"loaded ROM hash matches its bytes");
	Log("  loaded: %s sha256 %s title \"%s\"\n", rom.entry.path.c_str(), FK_Sha256Hex(rom.entry.sha256).c_str(),
		rom.entry.title.c_str());
	Check(FK_RomCatalogAddLoaded() && FK_RomCatalogFind(rom.entry.sha256, NULL), "loaded ROM added to the catalog");

	// FDS header rule.
	std::vector<uint8_t> fds(16 + 65500, 0x11);
	memcpy(&fds[0], "FDS\x1a\x01", 5);
	memset(&fds[5], 0, 11);
	FK_RomEntry e;
	uint8_t expect[32];
	FK_Sha256(&fds[16], 65500, expect);
	Check(FK_RomHashImage(&fds[0], fds.size(), &e) && e.fds && !memcmp(e.sha256, expect, 32) && e.size == 65500,
		"FDS image hashed without its 16-byte header");
	Check(!FK_RomHashImage((const uint8_t *)"garbage data here", 17, &e), "non-ROM data rejected");
}

void TestCatalog()
{
	const std::string dir = Env("FCEUXK_SELFTEST_ROMDIR");
	if (dir.empty())
	{
		Log("SKIP: catalog scan (FCEUXK_SELFTEST_ROMDIR not set)\n");
		return;
	}
	const std::string cache = FK_PathJoin(FK_PathDirectory(logPath), "rom-list.cache");
	FK_DeleteFile(cache);
	FK_RomCatalogSetFolder(dir);
	FK_RomCatalogSetCacheFile(cache);
	FK_RomCatalogScan();
	std::vector<FK_RomEntry> list = FK_RomCatalogList();
	size_t scanned = 0, zipped = 0;
	for (size_t i = 0; i < list.size(); i++)
	{
		if (!list[i].sessionOnly)
			scanned++;
		if (FK_PathExtensionLower(list[i].path) == ".zip")
			zipped++;
		Log("  entry: %s -> \"%s\"\n", list[i].path.c_str(), list[i].title.c_str());
	}
	Check(scanned >= 3 && zipped == 1, "catalog scan found the ROMs and the single-ROM zip (multi-ROM zip ignored)");
	Check(FK_FileExists(cache), "rom-list.cache written");
	std::vector<uint8_t> before;
	FK_ReadFile(cache, before, 1u << 20);
	FK_RomCatalogScan();
	std::vector<uint8_t> after;
	FK_ReadFile(cache, after, 1u << 20);
	Check(FK_RomCatalogList().size() == list.size() && before == after, "rescan reuses the cache");
}
void TestSettings()
{
	std::vector<uint8_t> original, now;
	FK_SettingsCapture(original);
	Check(original.size() == FK_SETTINGS_BLOB_SIZE && !memcmp(&original[0], "FKS\x01", 4), "settings capture");

	Check(!FK_SettingsApply(&original[0], 15), "settings: short blob rejected");
	std::vector<uint8_t> bad = Blob(0, 3, 0, 0, 0, 0, 0);
	Check(!FK_SettingsApply(&bad[0], bad.size()), "settings: region 3 rejected");
	bad = Blob(1 | 2, 0, 0, 0, 0, 0, 0);
	Check(!FK_SettingsApply(&bad[0], bad.size()), "settings: new PPU with overclocking rejected");
	bad = Blob(0, 0, 4, 0, 0, 0, 0);
	Check(!FK_SettingsApply(&bad[0], bad.size()), "settings: RAM init option 4 rejected");
	bad = Blob(0, 0, 0, 0, 1000, 0, 0);
	Check(!FK_SettingsApply(&bad[0], bad.size()), "settings: 1000 post-render scanlines rejected");
	bad = original;
	bad[0] = 'X';
	Check(!FK_SettingsApply(&bad[0], bad.size()), "settings: bad magic rejected");
	FK_SettingsCapture(now);
	Check(now == original, "settings unchanged by rejected blobs");

	// Player 1's settings: overclocked old PPU, PAL, RAM init 2, seed, sprite limit off, DIPs.
	const std::vector<uint8_t> host = Blob(2 | 4 | 8, 1, 2, 0x05, 10, 20, 0x12345678);
	Check(FK_SessionBegin(FK_SESSION_NATIVE, 2, 2, false), "session begin (player 2 of 2)");
	Check(FK_SettingsApply(&host[0], host.size()), "settings apply");
	FK_SettingsCapture(now);
	Check(now == host, "settings capture after apply equals player 1's blob");
	Check(FCEUI_GetRegion() == 1 && overclock_enabled && postrenderscanlines == 10 && vblankscanlines == 20 &&
		RAMInitOption == 2, "settings applied to the emulator");

	FCEUI_SetRegion(0, 0);
	FCEUI_DisableSpriteLimitation(0);
	FK_SettingsCapture(now);
	Check(now == host, "settings locked during the session (region, sprite limit)");
	Check(FK_SettingsLocked(), "FK_SettingsLocked during the session");

	FK_SettingsBeginConfigSave();
	std::vector<uint8_t> forConfig;
	const int palForConfig = pal_emulation, overclockForConfig = overclock_enabled;
	FK_SettingsEndConfigSave();
	FK_SettingsCapture(now);
	Check(palForConfig == (original[5] == 1 ? 1 : 0) && overclockForConfig == ((original[4] & 2) ? 1 : 0) && now == host,
		"config save sees the user's settings, session values come back afterwards");

	FK_SessionEnd();
	FK_SettingsCapture(now);
	Check(now == original, "settings restored after the session");
	FCEUI_SetRegion(original[5], 0);
}
void TestSavePolicyAsHost()
{
	Check(!FK_SaveBlocked(), "saves allowed offline");
	Check(FK_SessionBegin(FK_SESSION_KAILLERA, 1, 2, true), "session begin (player 1 of 2)");
	Check(!FK_SaveBlocked(), "saves allowed for player 1");
	Check(!FCEU_IsValidUI(FCEUI_LOADSTATE) && !FCEU_IsValidUI(FCEUI_PLAYMOVIE) && !FCEU_IsValidUI(FCEUI_RESET),
		"session blocks state loads, movie playback and reset");
	Check(FCEU_IsValidUI(FCEUI_SAVESTATE), "session allows saving states");
	FK_SessionEnd();
	Check(FCEU_IsValidUI(FCEUI_LOADSTATE), "state loads allowed again after the session");
}

void TestStateAndBattery()
{
	RunFrames(30);
	std::vector<uint8_t> s1, battery;
	Check(FK_SessionCaptureState(s1) && s1.size() > 16 && s1.size() < FK_STATE_SIZE_LIMIT, "state capture");
	std::vector<uint8_t> ram1(RAM, RAM + 0x800);
	RunFrames(60);
	const int frameBefore = currFrameCounter;
	if (RAM[0x7F0] == ram1[0x7F0])
		RAM[0x7F0] ^= 0xFF;   // make sure RAM differs from the saved state
	Check(FK_SessionApplyState(&s1[0], s1.size()), "state apply");
	Check(!memcmp(RAM, &ram1[0], 0x800), "state apply restores RAM");
	// The state restores FCEUX's frame counter (FRAM chunk) but no movie mode or movie data.
	Check(FCEUMOV_Mode(MOVIEMODE_INACTIVE) && currFrameCounter <= frameBefore, "state apply leaves the movie system alone");

	std::vector<uint8_t> broken = s1;
	broken[4] = 0xFF; broken[5] = 0xFF; broken[6] = 0xFF; broken[7] = 0x7F;  // 2 GiB body
	Check(!FK_SessionApplyState(&broken[0], broken.size()), "state with a huge size rejected");
	broken = s1;
	broken.resize(broken.size() / 2);
	Check(!FK_SessionApplyState(&broken[0], broken.size()), "truncated state rejected");
	Check(!FK_SessionApplyState((const uint8_t *)"FCSX", 4), "tiny state rejected");

	Check(FK_SessionCaptureBattery(battery), "battery capture");
	if (GameInfo->type != GIT_FDS && currCartInfo && currCartInfo->battery && !currCartInfo->SaveGame.empty() &&
		currCartInfo->SaveGame[0].bufptr)
	{
		CartInfo::SaveGame_t &g = currCartInfo->SaveGame[0];
		std::vector<uint8_t> original(g.bufptr, g.bufptr + g.buflen);
		memset(g.bufptr, 0xA5, g.buflen);
		Check(FK_SessionApplyBattery(&battery[0], battery.size()) && !memcmp(g.bufptr, &original[0], g.buflen),
			"battery apply restores the cartridge RAM");
		std::vector<uint8_t> shorter = battery;
		shorter.pop_back();
		Check(!FK_SessionApplyBattery(&shorter[0], shorter.size()), "battery with a wrong length rejected");
		Check(FK_SaveBlocked(), "applied battery marks the save as foreign (no .sav write until close)");
	}
	else
		Log("SKIP: battery apply (the test ROM has no battery RAM)\n");
}

uint8_t exchangeSeen = 0;
void Exchanger(uint8_t local, uint8_t pads[4], void *)
{
	exchangeSeen = local;
	pads[0] = 0x01; pads[1] = 0x02; pads[2] = 0x04; pads[3] = 0x08;
}

void TestInput()
{
	const bool fourscore = FCEUI_GetInputFourscore();
	Check(FK_SessionBegin(FK_SESSION_NATIVE, 2, 4, false), "session begin (4 players)");
	Check(FCEUI_GetInputFourscore(), "Four Score attached for 3-4 players");
	FK_SessionSetInputExchanger(Exchanger, NULL);
	RunFrames(1);
	Check(joy[0] == 1 && joy[1] == 2 && joy[2] == 4 && joy[3] == 8, "input exchanger replaces joy[0..3]");
	FK_SessionSetPlayerCount(2);
	Check(!FCEUI_GetInputFourscore(), "standard ports for 2 players");
	FK_SessionEnd();
	Check(FCEUI_GetInputFourscore() == fourscore, "offline input restored after the session");
	Check(FK_SaveBlocked(), "player 2 session keeps the save blocked until the game closes");
}
void TestChatMovie()
{
	std::string dir = Env("FCEUXK_SELFTEST_MOVIEDIR");
	if (dir.empty())
		dir = FK_PathDirectory(logPath);
	FK_AutoMovieSetDirectory(dir);
	FK_ChatSetRecordToMovie(true);
	FK_ChatSetShowOnScreen(true);
	FK_SetNetplayNickname("Tester");

	Check(!FK_ChatAvailable() || FK_MatterbridgeEnabled(FK_MATTERBRIDGE_OFFLINE), "chat unavailable offline without a movie");
	FK_AutoMovieSetEnabled(FK_AUTOMOVIE_OFFLINE, true);
	Check(FK_AutoMovieStart() && FK_AutoMovieIsOwned(), "automatic offline movie started");
	const std::string path = FK_AutoMovieCurrentPath();
	Log("  movie: %s\n", path.c_str());
	Check(FK_ChatAvailable(), "chat available while recording");
	const uint64_t transcriptStart = FK_ChatHistoryChangeCount();

	RunFrames(10);
	Check(FK_ChatPromptOpen() && FK_ChatPromptActive(), "chat prompt opens");
	const char *typed = "hello worldX";
	for (const char *p = typed; *p; p++)
		FK_ChatPromptChar((uint8_t)*p);
	FK_ChatPromptBackspace();
	FK_ChatPromptChar(0xE9);   // e with acute accent, stored as UTF-8
	FK_ChatPromptBackspace();
	Check(FK_ChatPromptText() == "hello world", "prompt editing (characters, UTF-8 backspace)");
	RunFrames(2);              // draws the prompt; local pads are zeroed while typing
	Check(joy[0] == 0, "local input suppressed while the prompt is open");
	const int frame1 = currFrameCounter;
	FK_ChatPromptEnter();
	Check(!FK_ChatPromptActive(), "Enter sends and closes the prompt");

	RunFrames(5);
	const int frame2 = currFrameCounter;
	FK_ChatReceive(2, "Bob", "hi there\nsecond line");
	FK_ChatFlushMovie();
	std::string text = ReadText(path);
	char want1[64], want2[64];
	snprintf(want1, sizeof(want1), "subtitle %d hello world\n", frame1);
	snprintf(want2, sizeof(want2), "subtitle %d Bob: hi there second line\n", frame2);
	Check(Contains(text, want1) && Contains(text, want2), "chat lines written to the fm2 while recording");
	Check(Contains(text, "comment author Tester\n"), "offline movie author is the local nickname");

	// The Chat window transcript: numbered lines, kinds, cleaned text, reads after a number.
	FK_ChatSystem("system\tline");
	std::vector<FK_ChatHistoryLine> transcript;
	FK_ChatHistoryRead(transcriptStart, transcript);
	Check(transcript.size() == 3 && transcript[0].kind == FK_CHAT_LINE_CHAT && transcript[0].text == "hello world" &&
		transcript[1].text == "Bob: hi there second line" && transcript[2].kind == FK_CHAT_LINE_SYSTEM &&
		transcript[2].text == "system line" && transcript[0].seq == transcriptStart + 1 && transcript[2].seq == transcriptStart + 3 &&
		FK_ChatHistoryChangeCount() == transcriptStart + 3, "transcript has the offline, received and system lines in order");
	transcript.clear();
	FK_ChatHistoryRead(transcriptStart + 2, transcript);
	Check(transcript.size() == 1 && transcript[0].seq == transcriptStart + 3, "transcript reads only lines after a number");
	for (int i = 0; i < FK_CHAT_HISTORY_MAX + 5; i++)
		FK_ChatLog(FK_CHAT_LINE_SYSTEM, "filler");
	transcript.clear();
	FK_ChatHistoryRead(0, transcript);
	Check(transcript.size() == FK_CHAT_HISTORY_MAX && transcript.back().seq == FK_ChatHistoryChangeCount() &&
		transcript.front().seq == FK_ChatHistoryChangeCount() - FK_CHAT_HISTORY_MAX + 1, "transcript keeps the newest lines");

	RunFrames(5);
	FK_ChatSubmit("debounced line");
	std::this_thread::sleep_for(std::chrono::milliseconds(2300));
	FK_ChatPoll();
	Check(Contains(ReadText(path), " debounced line\n"), "chat line written after the 2 s debounce");

	RunFrames(20);
	const int recorded = currFrameCounter;
	FK_AutoMovieStop();
	Check(!FCEUMOV_Mode(MOVIEMODE_RECORD) && FK_FileExists(path), "automatic movie stopped and kept");
	FK_AutoMovieSetEnabled(FK_AUTOMOVIE_OFFLINE, false);
	text = ReadText(path);
	Check(Contains(text, "version 3\n") && Contains(text, "savestate ") && Contains(text, want1) && Contains(text, want2),
		"final fm2 has the header, savestate and subtitles");

	// Reload and play: FCEUX parses the subtitles and shows them at their frames.
	movieSubtitles = true;
	Check(FCEUI_LoadMovie(path.c_str(), true, 0) && FCEUMOV_Mode(MOVIEMODE_PLAY), "fm2 with chat subtitles loads");
	Check(currMovieData.subtitles.size() == 3 && (int)currMovieData.records.size() == recorded,
		"reloaded movie has 3 subtitles and every frame");
	subtitleMessage.errmsg[0] = 0;
	while (currFrameCounter < frame1 + 1 && FCEUMOV_Mode(MOVIEMODE_PLAY))
		RunFrames(1);
	Check(!strcmp(subtitleMessage.errmsg, "hello world"), "subtitle shown during playback at its frame");
	transcript.clear();
	FK_ChatHistoryRead(FK_ChatHistoryChangeCount() - 1, transcript);
	Check(transcript.size() == 1 && transcript[0].kind == FK_CHAT_LINE_MOVIE && transcript[0].text == "hello world",
		"played subtitle appears in the transcript");
	RunFrames(recorded);
	Check(FCEUMOV_Mode(MOVIEMODE_FINISHED | MOVIEMODE_INACTIVE), "movie played to the end");
	Check(FK_SaveBlocked(), "saves blocked after a movie was played");
	FCEUI_StopMovie();
}
void TestSessionMovie()
{
	FK_AutoMovieSetEnabled(FK_AUTOMOVIE_KAILLERA, true);
	Check(FK_SessionBegin(FK_SESSION_KAILLERA, 1, 2, true), "Kaillera session begin");
	FK_SessionSetPlayerName(1, "Alice");
	FK_SessionSetPlayerName(2, "Bob\x01");
	FK_SessionSetServerLabel("Test Server (127.0.0.1:27888)");
	Check(FK_SessionAuthors() == "Alice, Bob", "session authors (names cleaned)");
	Check(FK_AutoMovieStart(), "automatic Kaillera movie started inside the session");
	const std::string path = FK_AutoMovieCurrentPath();
	Check(Contains(path, " kaillera"), "Kaillera movie file name");
	RunFrames(10);
	std::vector<uint8_t> state;
	FK_SessionCaptureState(state);
	FK_SessionApplyState(&state[0], state.size());   // synchronized load: new segment
	const std::string segment = FK_AutoMovieCurrentPath();
	Check(FK_AutoMovieIsOwned() && segment != path, "state load starts a new movie segment");
	RunFrames(10);
	FK_SessionEnd();
	Check(!FCEUMOV_Mode(MOVIEMODE_RECORD), "session end stops its movie");
	const std::string text = ReadText(path);
	Check(Contains(text, "comment author Alice, Bob\n") && Contains(text, "comment kaillera server Test Server (127.0.0.1:27888)\n"),
		"Kaillera movie has the author and server comments");
	Check(Contains(ReadText(segment), "comment author Alice, Bob\n") && Contains(ReadText(segment), "savestate "),
		"second segment has the comments and starts from a savestate");
	FK_AutoMovieSetEnabled(FK_AUTOMOVIE_KAILLERA, false);
}

// Online games that start from the synchronized power-on record a movie from that power-on:
// FCEUX's playback (power-on with the movie's RAM init option and seed, save RAM cleared, the
// saveram written back) must give the same machine.
void TestPowerOnMovie()
{
	const int userRamInit = RAMInitOption, userSeed = RAMInitSeed;
	if (!currCartInfo || !currCartInfo->battery || currCartInfo->SaveGame.empty() || !currCartInfo->SaveGame[0].bufptr)
	{
		Check(false, "power-on movie: the fixture has battery RAM");
		return;
	}
	CartInfo::SaveGame_t &save = currCartInfo->SaveGame[0];
	std::vector<uint8_t> hostSave(save.buflen);
	for (size_t i = 0; i < hostSave.size(); i++)
		hostSave[i] = (uint8_t)(i * 7 + 3);
	std::vector<uint8_t> blob;
	FK_SessionCaptureBattery(blob);   // layout of this cart; the data is replaced below
	const size_t data = blob.size() - save.buflen;
	memcpy(&blob[data], &hostSave[0], hostSave.size());

	FK_AutoMovieSetEnabled(FK_AUTOMOVIE_KAILLERA, true);
	Check(FK_SessionBegin(FK_SESSION_KAILLERA, 2, 2, false), "power-on movie: session begin (player 2)");
	// Player 1's settings: random RAM init with a seed, so RAM after power-on depends on it.
	const std::vector<uint8_t> host = Blob(0, 0, 3, 0, 0, 0, 0x2468ACE1u);
	Check(FK_SettingsApply(&host[0], host.size()), "power-on movie: player 1's settings (random RAM init, seed)");
	memset(save.bufptr, 0x77, save.buflen);   // this player's own save
	Check(FK_SessionPowerCycle(), "power-on movie: synchronized power cycle");
	Check(save.bufptr[0] == 0x77 && save.bufptr[save.buflen - 1] == 0x77, "power cycle keeps the local battery");
	Check(FK_SessionApplyBattery(&blob[0], blob.size()) && !memcmp(save.bufptr, &hostSave[0], save.buflen), "player 1's battery applied");
	std::vector<uint8_t> ram(RAM, RAM + 0x800);
	Check(FK_AutoMovieStartAtPowerOn() && FK_AutoMovieIsOwned(), "power-on movie started");
	Check(!memcmp(RAM, &ram[0], 0x800) && !memcmp(save.bufptr, &hostSave[0], save.buflen), "starting the movie did not power-cycle again");
	const std::string path = FK_AutoMovieCurrentPath();
	std::vector<uint32_t> crcs;
	for (int i = 0; i < 20; i++)
	{
		RunFrames(1);
		crcs.push_back(FK_Crc32(FK_Crc32(0, RAM, 0x800), save.bufptr, save.buflen));
	}
	FK_SessionEnd();
	const std::string text = ReadText(path);
	Check(!Contains(text, "\nsavestate ") && Contains(text, "\nsaveram ") && Contains(text, "\nRAMInitOption 3\n") &&
		Contains(text, "\nRAMInitSeed 610839777\n"), "fm2 header: saveram, no savestate, player 1's RAM init and seed");

	// Play it back on a machine with other RAM, another save and other settings.
	RAMInitOption = 0;
	RAMInitSeed = 1;
	memset(RAM, 0x55, 0x800);
	memset(save.bufptr, 0x11, save.buflen);
	Check(FCEUI_LoadMovie(path.c_str(), true, 0) && FCEUMOV_Mode(MOVIEMODE_PLAY), "power-on movie loads");
	Check(!memcmp(RAM, &ram[0], 0x800), "playback powers on with the same RAM (seeded random init)");
	Check(!memcmp(save.bufptr, &hostSave[0], save.buflen), "playback has player 1's battery (saveram)");
	bool same = true;
	for (int i = 0; i < 20 && same; i++)
	{
		RunFrames(1);
		same = FCEUMOV_Mode(MOVIEMODE_PLAY | MOVIEMODE_FINISHED) && crcs[i] == FK_Crc32(FK_Crc32(0, RAM, 0x800), save.bufptr, save.buflen);
	}
	Check(same, "playback matches the recorded frames");
	FCEUI_StopMovie();
	RAMInitOption = userRamInit;
	RAMInitSeed = userSeed;
	FK_AutoMovieSetEnabled(FK_AUTOMOVIE_KAILLERA, false);
}
bool LayoutSender(const char *, const char *, void *) { return true; }

// Chat lines, the prompt and FCEUX's own bottom overlays must never share a pixel, and chat must stay
// inside the visible NES picture (clipped sides, movie icon at the right edge). The chat is drawn into the
// 256x240 emulated picture itself, so it is scaled with the game and is native size at 1x.
void TestChatLayout()
{
	const uint8 kEmpty = 0xEE;   // not a palette index FCEUX's text uses
	const int oldFrame = frame_display, oldRerecord = rerecord_display, oldInput = input_display;
	const bool oldLag = lagCounterDisplay;
	const int oldClip = ClipSidesOffset;
	Check(FK_SessionBegin(FK_SESSION_NATIVE, 1, 2, true), "layout: session begin");
	FK_ChatSetSender(LayoutSender, NULL);
	FK_ChatSetSenderEchoes(false);
	FK_ChatReceive(2, "Name2", "one");
	FK_ChatReceive(2, "Name2", "a long chat message that is wider than the NES picture and has to wrap onto a second line cleanly");
	FK_ChatReceive(1, "Name1", "three");
	FK_ChatReceive(2, "Name2", "four");
	FK_ChatReceive(1, "Name1", "five");
	FK_ChatReceive(2, "Name2", "six WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW");
	Check(FK_ChatPromptOpen(), "layout: prompt opens");
	for (const char *c = "typing a message"; *c; c++)
		FK_ChatPromptChar((uint8)*c);

	const int combos[][5] = {
		// frame counter, lag counter, rerecord count, input display, clipped sides
		{0, 0, 0, 0, 0}, {1, 1, 1, 0, 0}, {1, 1, 1, 4, 0}, {0, 1, 0, 2, 8}, {1, 0, 1, 4, 8},
	};
	std::vector<uint8> overlays(256 * 256), chat(256 * 256);
	int overlaps = 0, outside = 0, chatPixels = 0;
	for (size_t c = 0; c < sizeof(combos) / sizeof(combos[0]); c++)
	{
		frame_display = combos[c][0];
		lagCounterDisplay = combos[c][1] != 0;
		rerecord_display = combos[c][2];
		input_display = combos[c][3];
		ClipSidesOffset = combos[c][4];

		// FCEUX's overlays as FCEU_PutImage draws them, into an empty picture.
		memset(&overlays[0], kEmpty, overlays.size());
		uint8 *saved = XBuf;
		XBuf = &overlays[0];
		FCEU_DrawMovies(XBuf);
		FCEU_DrawLagCounter(XBuf);
		for (int i = 0; i < input_display; i++)
		{
			uint8 *r = XBuf + (FSettings.LastSLine - 9) * 256 + 20 + 56 * i;
			for (int y = 0; y < 9; y++)
				memset(r + y * 256, 0xC1, 34);
		}
		snprintf(guiMessage.errmsg, sizeof(guiMessage.errmsg), "State 1 loaded. A message line.");
		guiMessage.howlong = 100;
		guiMessage.linesFromBottom = 0;
		guiMessage.isMovieMessage = false;
		DrawMessage(false);
		guiMessage.howlong = 0;
		XBuf = saved;

		memset(&chat[0], kEmpty, chat.size());
		FK_ChatDraw(&chat[0]);

		const int right = 256 - ClipSidesOffset - 20;   // movie play/record icon starts 16 pixels from the edge
		for (int y = 0; y < 256; y++)
			for (int x = 0; x < 256; x++)
			{
				const int i = y * 256 + x;
				if (chat[i] == kEmpty)
					continue;
				chatPixels++;
				if (overlays[i] != kEmpty)
					overlaps++;
				if (x < ClipSidesOffset || x >= right || y < FSettings.FirstSLine || y > FSettings.LastSLine)
					outside++;
			}

		const std::string dir = Env("FCEUXK_SELFTEST_SHOTDIR");
		if (!dir.empty())
		{
			// 24-bit BMP of the visible picture: overlays, then chat on top, dark blue where nothing is drawn.
			char name[64];
			snprintf(name, sizeof(name), "/chat-layout-%d.bmp", (int)c);
			FILE *f = FK_FileOpen(dir + name, "wb");
			if (f)
			{
				const int h = FSettings.LastSLine - FSettings.FirstSLine + 1;
				const uint32 size = 54 + 256 * 3 * h;
				uint8 hdr[54] = {'B', 'M'};
				memcpy(hdr + 2, &size, 4);
				hdr[10] = 54; hdr[14] = 40; hdr[18] = 0; hdr[19] = 1; // width 256
				memcpy(hdr + 22, &h, 4);
				hdr[26] = 1; hdr[28] = 24;
				fwrite(hdr, 1, 54, f);
				for (int y = FSettings.LastSLine; y >= FSettings.FirstSLine; y--)
					for (int x = 0; x < 256; x++)
					{
						uint8 v = chat[y * 256 + x] != kEmpty ? chat[y * 256 + x] : overlays[y * 256 + x];
						uint8 rgb[3] = {96, 24, 16};   // BGR
						if (v != kEmpty)
						{
							uint8 r, g, b;
							FCEUD_GetPalette(v, &r, &g, &b);
							rgb[0] = b; rgb[1] = g; rgb[2] = r;
						}
						if (x < ClipSidesOffset || x >= 256 - ClipSidesOffset)
							rgb[0] /= 3, rgb[1] /= 3, rgb[2] /= 3;   // hidden by clipped sides
						fwrite(rgb, 1, 3, f);
					}
				fclose(f);
			}
		}
	}
	Check(chatPixels > 0, "layout: chat and prompt drawn");
	Check(overlaps == 0, "layout: chat never overlaps the frame/lag/rerecord counters, input display or messages");
	Check(outside == 0, "layout: chat stays inside the visible picture, clear of the movie icon");
	if (overlaps || outside)
		Log("  layout: %d overlapping and %d outside pixels\n", overlaps, outside);

	FK_ChatPromptEscape();
	FK_ChatSetSender(NULL, NULL);
	FK_SessionEnd();
	frame_display = oldFrame; rerecord_display = oldRerecord; input_display = oldInput;
	lagCounterDisplay = oldLag; ClipSidesOffset = oldClip;
}

void RunAll()
{
	logFile = FK_FileOpen(logPath, "wb");
	Log("FCEUXK self-test\n");
	TestIdentity();
	TestCatalog();
	TestSavePolicyAsHost();
	TestStateAndBattery();
	TestSettings();
	TestInput();
	TestChatMovie();
	TestSessionMovie();
	TestPowerOnMovie();
	TestChatLayout();
	Log("%s: %d checks, %d failures\n", failures ? "FAILED" : "ALL PASSED", checks, failures);
	if (logFile)
		fclose(logFile);
}
}

void FK_SelfTestRequest(const char *path)
{
	if (!path || !*path)
		return;
	logPath = path;
	pending = true;
}

void FK_SelfTestPoll(void)
{
	if (!pending || running || !GameInfo)
		return;
	pending = false;
	running = true;
	RunAll();
	// Leave without saving the configuration or the battery file of the test ROM.
	exit(failures ? 1 : 0);
}
