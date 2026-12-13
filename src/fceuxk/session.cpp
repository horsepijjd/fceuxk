// FCEUXK - the shared online-session model.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Save prevention and settings sync follow the Snes9x++ Kaillera design by the same author.

#include "session.h"
#include "automovie.h"
#include "chat.h"
#include "fsutil.h"
#include "kaillera_sync.h"   // FDS disk delta

#include "../types.h"
#include "../fceu.h"
#include "../driver.h"
#include "../git.h"
#include "../cart.h"
#include "../cheat.h"
#include "../input.h"
#include "../movie.h"
#include "../state.h"
#include "../emufile.h"
#include "../fds.h"

#include <zlib.h>

#include <string.h>

extern int pal_emulation;
extern int RAMInitSeed;
extern uint8 vsdip;
bool FCEUI_GetDisableSpriteLimitation(void);   // ppu.cpp (FCEUXK)
bool FDS_ExportDisks(std::vector<uint8> &out);  // fds.cpp (FCEUXK)
bool FDS_ImportDisks(const uint8 *data, size_t size);
bool FDS_ExportOriginalDisks(std::vector<uint8> &out);

namespace
{
struct Settings
{
	bool newPpu, overclock, skip7bit, noSpriteLimit;
	int region, ramInit, postRender, vblank;
	uint8_t dips;
	uint32_t seed;
};

struct Session
{
	FK_SessionKind kind;
	int localPlayer;
	int playerCount;
	bool host;
	std::string names[FK_MAX_PLAYERS];
	std::string serverLabel;
	Session() : kind(FK_SESSION_NONE), localPlayer(0), playerCount(0), host(false) {}
};

Session session;
FK_InputExchanger exchanger = NULL;
void *exchangerUser = NULL;
FK_SessionUiFilter uiFilter = NULL;
void *uiFilterUser = NULL;
std::string netplayNick;
FK_SessionEndedFn endedCallback = NULL;
void *endedUser = NULL;

bool savedInputValid = false;
FK_SavedInput savedInput;
bool savedSettingsValid = false;
Settings savedSettings;
bool savedCheatsValid = false;
int savedGlobalCheatDisabled = 0;
int savedGameGenie = 0;

bool applyingSettings = false;     // core setters allow changes while true
bool foreignSave = false;          // sticky until the game closes
bool moviePlayedOnGame = false;    // sticky until the game closes
Settings configSwap;               // session values parked during a config save
bool configSwapActive = false;
const char *blockReason = "";

std::string CleanName(const char *name)
{
	std::string out;
	if (!name)
		return out;
	for (const char *p = name; *p && out.size() < FK_NAME_MAX; p++)
	{
		unsigned char c = (unsigned char)*p;
		out += (c < 0x20 || c == 0x7f) ? ' ' : (char)c;
	}
	// Do not leave half a UTF-8 sequence at the end.
	size_t end = out.size();
	size_t lead = end;
	while (lead > 0 && ((unsigned char)out[lead - 1] & 0xC0) == 0x80)
		lead--;
	if (lead > 0 && ((unsigned char)out[lead - 1] & 0x80))
	{
		const unsigned char c = (unsigned char)out[lead - 1];
		const size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
		if (end - (lead - 1) < need)
			out.resize(lead - 1);
	}
	while (!out.empty() && out[out.size() - 1] == ' ')
		out.erase(out.size() - 1);
	size_t start = out.find_first_not_of(' ');
	return start == std::string::npos ? std::string() : out.substr(start);
}

Settings ReadSettings()
{
	Settings s;
	s.newPpu = newppu != 0;
	s.overclock = overclock_enabled;
	s.skip7bit = skip_7bit_overclocking;
	s.noSpriteLimit = FCEUI_GetDisableSpriteLimitation();
	s.region = FCEUI_GetRegion();
	s.ramInit = RAMInitOption;
	s.postRender = postrenderscanlines;
	s.vblank = vblankscanlines;
	s.dips = vsdip;
	s.seed = (uint32_t)RAMInitSeed;
	return s;
}

void WriteSettings(const Settings &s)
{
	applyingSettings = true;
	if ((newppu != 0) != s.newPpu)
		FCEU_TogglePPU();          // also fixes normalscanlines; turns overclocking off for new PPU
	overclock_enabled = s.overclock;
	skip_7bit_overclocking = s.skip7bit;
	postrenderscanlines = s.postRender;
	vblankscanlines = s.vblank;
	FCEUI_SetRegion(s.region, 0);  // recomputes totalscanlines with the values above
	FCEUI_DisableSpriteLimitation(s.noSpriteLimit ? 1 : 0);
	RAMInitOption = s.ramInit;
	RAMInitSeed = (int)s.seed;
	vsdip = s.dips;
	applyingSettings = false;
}

// Raw copy without side effects (config saving only).
void PokeSettings(const Settings &s)
{
	newppu = s.newPpu ? 1 : 0;
	overclock_enabled = s.overclock;
	skip_7bit_overclocking = s.skip7bit;
	postrenderscanlines = s.postRender;
	vblankscanlines = s.vblank;
	pal_emulation = s.region == 1 ? 1 : 0;
	dendy = s.region == 2 ? 1 : 0;
	RAMInitOption = s.ramInit;
	RAMInitSeed = (int)s.seed;
}
void ApplySessionInput(int players)
{
	// Standard pads; the Four Score for 3-4 players. Every player's pad is fed by the exchanger.
	FCEUD_SetInput(players > 2, false, SI_GAMEPAD, SI_GAMEPAD, SIFC_NONE);
}

void SaveOfflineInput()
{
	savedInput.fourscore = FCEUI_GetInputFourscore();
	savedInput.microphone = FCEUI_GetInputMicrophone();
	savedInput.port0 = joyports[0].type;
	savedInput.port1 = joyports[1].type;
	savedInput.portFC = portFC.type;
	savedInputValid = true;
}

void RestoreOfflineInput()
{
	if (!savedInputValid)
		return;
	savedInputValid = false;
	FCEUD_SetInput(savedInput.fourscore, savedInput.microphone, (ESI)savedInput.port0,
		(ESI)savedInput.port1, (ESIFC)savedInput.portFC);
}
}

bool FK_SessionBegin(FK_SessionKind kind, int localPlayer, int playerCount, bool host)
{
	if (kind == FK_SESSION_NONE || localPlayer < 0 || localPlayer > FK_MAX_PLAYERS ||
		playerCount < 1 || playerCount > FK_MAX_PLAYERS || localPlayer > playerCount || !GameInfo)
		return false;
	if (session.kind != FK_SESSION_NONE)
		FK_SessionEnd();

	// An offline automatic movie belongs to the offline game; the transport starts the session's.
	FK_AutoMovieStop();
	if (FCEUMOV_Mode(MOVIEMODE_PLAY | MOVIEMODE_FINISHED))
		FCEUI_StopMovie();

	session = Session();
	session.kind = kind;
	session.localPlayer = localPlayer;
	session.playerCount = playerCount;
	session.host = host;

	SaveOfflineInput();
	ApplySessionInput(playerCount);

	// Cheats and Game Genie are off for everyone. An active Game Genie has patched the game's
	// read handlers, so close it and power-cycle; the transport synchronizes state afterwards.
	savedGlobalCheatDisabled = globalCheatDisabled;
	savedGameGenie = FSettings.GameGenie;
	savedCheatsValid = true;
	applyingSettings = true;
	FCEUI_GlobalToggleCheat(0);
	FSettings.GameGenie = 0;
	if (geniestage)
	{
		FCEU_CloseGenie();
		PowerNES();
	}
	applyingSettings = false;

	if (localPlayer != 1)
		FK_SaveMarkForeign();
	FK_ChatOnSessionChanged();
	return true;
}

void FK_SessionEnd(void)
{
	if (session.kind == FK_SESSION_NONE)
		return;
	FK_AutoMovieStop();
	FK_SettingsRestore();
	RestoreOfflineInput();
	if (savedCheatsValid)
	{
		savedCheatsValid = false;
		applyingSettings = true;
		FCEUI_GlobalToggleCheat(savedGlobalCheatDisabled ? 0 : 1);
		FSettings.GameGenie = savedGameGenie;
		applyingSettings = false;
	}
	session = Session();
	exchanger = NULL;
	exchangerUser = NULL;
	uiFilter = NULL;
	uiFilterUser = NULL;
	FK_SessionSetStateLoadHooks(NULL, NULL, NULL);
	FK_ChatOnSessionChanged();
}
bool FK_SessionActive(void) { return session.kind != FK_SESSION_NONE; }
FK_SessionKind FK_SessionGetKind(void) { return session.kind; }
int FK_SessionLocalPlayer(void) { return session.localPlayer; }
int FK_SessionPlayerCount(void) { return session.playerCount; }
bool FK_SessionIsHost(void) { return session.host; }

bool FK_SessionSetPlayerCount(int playerCount)
{
	if (!FK_SessionActive() || playerCount < 1 || playerCount > FK_MAX_PLAYERS || session.localPlayer > playerCount)
		return false;
	if ((playerCount > 2) != (session.playerCount > 2))
		ApplySessionInput(playerCount);
	session.playerCount = playerCount;
	return true;
}

void FK_SessionSetPlayerName(int player, const char *name)
{
	if (player >= 1 && player <= FK_MAX_PLAYERS)
		session.names[player - 1] = CleanName(name);
}

std::string FK_SessionGetPlayerName(int player)
{
	return player >= 1 && player <= FK_MAX_PLAYERS ? session.names[player - 1] : std::string();
}

std::string FK_SessionAuthors(void)
{
	std::string out;
	for (int i = 1; i <= session.playerCount && i <= FK_MAX_PLAYERS; i++)
	{
		if (!out.empty())
			out += ", ";
		std::string name = session.names[i - 1];
		if (name.empty())
		{
			char tmp[16];
			snprintf(tmp, sizeof(tmp), "Player %d", i);
			name = tmp;
		}
		out += name;
	}
	return out;
}

void FK_SessionSetServerLabel(const char *label)
{
	std::string s = label ? label : "";
	for (size_t i = 0; i < s.size(); i++)
	{
		if ((unsigned char)s[i] < 0x20)
			s[i] = ' ';   // one line in the movie header
	}
	session.serverLabel = s.substr(0, 200);
}

std::string FK_SessionGetServerLabel(void) { return session.serverLabel; }

void FK_SetNetplayNickname(const char *name) { netplayNick = CleanName(name); }
std::string FK_GetNetplayNickname(void) { return netplayNick; }

// section NULL: the first "key=" anywhere in the file.
static std::string ReadN02(const std::string &dir, const char *section, const char *key)
{
	std::vector<uint8_t> data;
	if (dir.empty() || !key || !FK_ReadFile(FK_PathJoin(dir, "n02.ini"), data, 256 * 1024))
		return std::string();
	const std::string text(data.begin(), data.end());
	const std::string want = std::string(key) + "=";
	const std::string header = section ? "[" + std::string(section) + "]" : std::string();
	bool inSection = !section;
	size_t pos = 0;
	while (pos < text.size())
	{
		size_t end = text.find_first_of("\r\n", pos);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(pos, end - pos);
		size_t start = line.find_first_not_of(" \t");
		if (section && start != std::string::npos && line[start] == '[')
			inSection = line.compare(start, header.size(), header) == 0;
		else if (inSection && start != std::string::npos && line.compare(start, want.size(), want) == 0)
			return CleanName(line.substr(start + want.size()).c_str());
		pos = end + 1;
	}
	return std::string();
}

std::string FK_ReadN02Value(const std::string &dir, const char *key)
{
	return ReadN02(dir, NULL, key);
}

std::string FK_ReadN02SectionValue(const std::string &dir, const char *section, const char *key)
{
	return section ? ReadN02(dir, section, key) : std::string();
}

std::string FK_KailleraNickname(const std::string &exeDir, const std::string &romDir)
{
	std::string nick = FK_ReadN02Value(exeDir, "nick");
	if (nick.empty())
		nick = FK_ReadN02Value(romDir, "nick");
	return nick.empty() ? netplayNick : nick;
}
void FK_SessionSetInputExchanger(FK_InputExchanger fn, void *user)
{
	exchanger = fn;
	exchangerUser = user;
}

void FK_SessionExchangeInput(uint8_t joy[4])
{
	if (session.kind == FK_SESSION_NONE || !exchanger || FCEUMOV_Mode(MOVIEMODE_PLAY))
		return;
	exchanger(joy[0], joy, exchangerUser);
}

void FK_SessionSetUiFilter(FK_SessionUiFilter fn, void *user)
{
	uiFilter = fn;
	uiFilterUser = user;
}

static bool internalUi = false;

// Lets core modules (automatic movies) use actions the session blocks for the user.
void FK_SessionInternalUi(bool allow)
{
	internalUi = allow;
}

bool FK_SessionAllowsUI(int ui)
{
	if (session.kind == FK_SESSION_NONE || internalUi)
		return true;
	if (uiFilter)
		return uiFilter(ui, uiFilterUser);
	return FK_SessionDefaultAllowsUI(ui);
}

bool FK_SessionUiIsStateLoad(int ui)
{
	return ui == FCEUI_LOADSTATE || ui == FCEUI_QUICKLOAD;
}

bool FK_SessionDefaultAllowsUI(int ui)
{
	switch (ui)
	{
	case FCEUI_PLAYMOVIE:
	case FCEUI_RECORDMOVIE:
	case FCEUI_PLAYFROMBEGINNING:
	case FCEUI_TOGGLERECORDINGMOVIE:
	case FCEUI_TRUNCATEMOVIE:
	case FCEUI_INSERT1FRAME:
	case FCEUI_DELETE1FRAME:
	case FCEUI_TASEDITOR:
	case FCEUI_LOADSTATE:
	case FCEUI_QUICKLOAD:
	case FCEUI_RESET:
	case FCEUI_POWER:
	case FCEUI_EJECT_DISK:
	case FCEUI_SWITCH_DISK:
	case FCEUI_INSERT_COIN:
	case FCEUI_INPUT_BARCODE:
		return false;
	default:
		return true;
	}
}

static FK_StateLoadBeforeFn stateLoadBefore = NULL;
static FK_StateLoadAfterFn stateLoadAfter = NULL;
static void *stateLoadUser = NULL;
static bool stateLoadPending = false;

void FK_SessionSetStateLoadHooks(FK_StateLoadBeforeFn before, FK_StateLoadAfterFn after, void *user)
{
	stateLoadBefore = before;
	stateLoadAfter = after;
	stateLoadUser = user;
	stateLoadPending = false;
}

bool FK_SessionBeforeUserStateLoad(void)
{
	stateLoadPending = false;
	if (session.kind == FK_SESSION_NONE || !stateLoadBefore)
		return true;
	if (!stateLoadBefore(stateLoadUser))
		return false;
	stateLoadPending = true;
	return true;
}

void FK_SessionAfterUserStateLoad(bool ok)
{
	if (!stateLoadPending)
		return;
	stateLoadPending = false;
	if (session.kind != FK_SESSION_NONE && stateLoadAfter)
		stateLoadAfter(ok, stateLoadUser);
}

bool FK_SessionPowerCycle(void)
{
	if (session.kind == FK_SESSION_NONE || !GameInfo)
		return false;
	// The power-on of FCEUX's movie playback (movie.cpp poweron(true)): no new RAM seed, the
	// save RAM cleared (GI_RESETSAVE), then the save RAM written back (the movie's saveram here
	// the local battery, which FK_SessionApplyBattery then replaces on the other players). A
	// movie recorded from this point (FK_AutoMovieStartAtPowerOn) therefore plays back exactly.
	std::vector<std::vector<uint8> > saved;
	const bool cart = GameInfo->type != GIT_FDS && GameInfo->type != GIT_NSF && currCartInfo && currCartInfo->battery;
	if (cart)
	{
		for (size_t i = 0; i < currCartInfo->SaveGame.size(); i++)
		{
			const CartInfo::SaveGame_t &g = currCartInfo->SaveGame[i];
			saved.push_back(g.bufptr ? std::vector<uint8>(g.bufptr, g.bufptr + g.buflen) : std::vector<uint8>());
		}
	}
	extern int disableBatteryLoading;   // cart.cpp
	const int savedDisable = disableBatteryLoading;
	applyingSettings = true;
	disableBatteryLoading = 1;
	PowerNES();
	disableBatteryLoading = savedDisable;
	applyingSettings = false;
	if (cart)
	{
		for (size_t i = 0; i < saved.size() && i < currCartInfo->SaveGame.size(); i++)
		{
			const CartInfo::SaveGame_t &g = currCartInfo->SaveGame[i];
			if (g.bufptr && g.buflen == saved[i].size() && !saved[i].empty())
				memcpy(g.bufptr, &saved[i][0], g.buflen);
		}
	}
	return true;
}

bool FK_SaveBlocked(void)
{
	if (session.kind != FK_SESSION_NONE && session.localPlayer != 1)
		blockReason = "another player's save is loaded in this online session";
	else if (foreignSave)
		blockReason = "another player's save or state was loaded";
	else if (moviePlayedOnGame || FCEUMOV_Mode(MOVIEMODE_PLAY | MOVIEMODE_FINISHED))
		blockReason = "a movie was played";
	else
	{
		blockReason = "";
		return false;
	}
	return true;
}

const char *FK_SaveBlockedReason(void)
{
	FK_SaveBlocked();
	return blockReason;
}

void FK_SaveMarkForeign(void)
{
	foreignSave = true;
}

// Core hooks (hooks.cpp).
void FK_SessionSetEndedCallback(FK_SessionEndedFn fn, void *user)
{
	endedCallback = fn;
	endedUser = user;
}

void FK_SessionEndByCore(void)
{
	if (session.kind == FK_SESSION_NONE)
		return;
	FK_SessionEndedFn fn = endedCallback;
	void *user = endedUser;
	FK_SessionEnd();
	if (fn)
		fn(user);
}

void FK_SessionOnMoviePlaybackStarted(void)
{
	moviePlayedOnGame = true;
}

void FK_SessionOnGameClosed(void)
{
	foreignSave = false;
	moviePlayedOnGame = false;
}
// ---- settings --------------------------------------------------------------------------------
bool FK_SettingsCapture(std::vector<uint8_t> &out)
{
	const Settings s = ReadSettings();
	out.assign(FK_SETTINGS_BLOB_SIZE, 0);
	out[0] = 'F'; out[1] = 'K'; out[2] = 'S'; out[3] = 1;
	out[4] = (uint8_t)((s.newPpu ? 1 : 0) | (s.overclock ? 2 : 0) | (s.skip7bit ? 4 : 0) | (s.noSpriteLimit ? 8 : 0));
	out[5] = (uint8_t)s.region;
	out[6] = (uint8_t)s.ramInit;
	out[7] = s.dips;
	const int post = s.postRender < 0 ? 0 : s.postRender > 999 ? 999 : s.postRender;
	const int vbl = s.vblank < 0 ? 0 : s.vblank > 999 ? 999 : s.vblank;
	out[8] = (uint8_t)post; out[9] = (uint8_t)(post >> 8);
	out[10] = (uint8_t)vbl; out[11] = (uint8_t)(vbl >> 8);
	for (int i = 0; i < 4; i++)
		out[12 + i] = (uint8_t)(s.seed >> (8 * i));
	return true;
}

bool FK_SettingsApply(const uint8_t *data, size_t size)
{
	if (!data || size != FK_SETTINGS_BLOB_SIZE || memcmp(data, "FKS\x01", 4))
		return false;
	Settings s;
	const uint8_t flags = data[4];
	s.newPpu = (flags & 1) != 0;
	s.overclock = (flags & 2) != 0;
	s.skip7bit = (flags & 4) != 0;
	s.noSpriteLimit = (flags & 8) != 0;
	s.region = data[5];
	s.ramInit = data[6];
	s.dips = data[7];
	s.postRender = data[8] | (data[9] << 8);
	s.vblank = data[10] | (data[11] << 8);
	s.seed = (uint32_t)data[12] | ((uint32_t)data[13] << 8) | ((uint32_t)data[14] << 16) | ((uint32_t)data[15] << 24);
	if ((flags & ~15) || s.region > 2 || s.ramInit > 3 || s.postRender > 999 || s.vblank > 999 ||
		(s.newPpu && s.overclock))
		return false;
	if (!savedSettingsValid)
	{
		savedSettings = ReadSettings();
		savedSettingsValid = true;
	}
	WriteSettings(s);
	return true;
}

void FK_SettingsRestore(void)
{
	if (!savedSettingsValid)
		return;
	savedSettingsValid = false;
	WriteSettings(savedSettings);
}

bool FK_SettingsLocked(void)
{
	return session.kind != FK_SESSION_NONE;
}

bool FK_SettingsChangeAllowed(void)
{
	if (applyingSettings || session.kind == FK_SESSION_NONE)
		return true;
	FCEU_DispMessage("Emulation settings cannot be changed during an online session.", 0);
	return false;
}

void FK_SettingsBeginConfigSave(void)
{
	if (configSwapActive)
		return;
	configSwapActive = true;
	configSwap = ReadSettings();
	configSwap.region = FCEUI_GetRegion();
	if (savedSettingsValid)
		PokeSettings(savedSettings);
	if (savedCheatsValid)
		globalCheatDisabled = savedGlobalCheatDisabled;
}

void FK_SettingsEndConfigSave(void)
{
	if (!configSwapActive)
		return;
	configSwapActive = false;
	if (savedSettingsValid)
		PokeSettings(configSwap);
	if (savedCheatsValid)
		globalCheatDisabled = 1;
}

bool FK_SessionGetSavedInput(FK_SavedInput *out)
{
	if (!savedInputValid)
		return false;
	if (out)
		*out = savedInput;
	return true;
}
// ---- state and battery -------------------------------------------------------------------------
namespace
{
// Hides any movie from the savestate code: no movie chunks are written or read, no rerecord is
// counted and the movie timeline checks are skipped.
struct MovieHidden
{
	EMOVIEMODE saved;
	MovieHidden() : saved(movieMode) { movieMode = MOVIEMODE_INACTIVE; }
	~MovieHidden() { movieMode = saved; }
};

uint32_t Le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Checks the chunk list of an uncompressed FCEUX state body. FCEUX's loader trusts some chunk
// sizes (the back buffer chunk is copied into a fixed 64 KiB buffer), so reject anything odd.
bool ValidStateBody(const uint8_t *body, size_t size)
{
	size_t pos = 0;
	while (pos < size)
	{
		if (size - pos < 5)
			return false;
		const uint8_t type = body[pos];
		const uint32_t len = Le32(body + pos + 1);
		pos += 5;
		if (len > size - pos)
			return false;
		switch (type)
		{
		case 1: case 2: case 3: case 4: case 5: case 31: case 0x10: case 0x52:
			break;
		case 8:
			if (len != 256 * 256 && len != 256 * 256 + 8)
				return false;
			break;
		default:
			return false; // includes movie chunks 6 and 7
		}
		pos += len;
	}
	return true;
}
}

bool FK_SessionCaptureState(std::vector<uint8_t> &out, int level)
{
	out.clear();
	if (!GameInfo)
		return false;
	EMUFILE_MEMORY ms;
	bool ok;
	{
		MovieHidden hidden;
		const bool savedCompress = compressSavestates;
		compressSavestates = true;
		ok = FCEUSS_SaveMS(&ms, level >= Z_BEST_SPEED && level <= Z_BEST_COMPRESSION ? level : Z_BEST_SPEED);
		compressSavestates = savedCompress;
	}
	if (!ok || ms.size() == 0 || ms.size() > FK_STATE_SIZE_LIMIT)
		return false;
	out.assign(ms.get_vec()->begin(), ms.get_vec()->begin() + ms.size());
	return true;
}
bool FK_SessionApplyState(const uint8_t *data, size_t size)
{
	if (!GameInfo || !data || size < 16 || size > FK_STATE_SIZE_LIMIT || memcmp(data, "FCSX", 4))
		return false;
	const uint32_t total = Le32(data + 4);
	const uint32_t compressed = Le32(data + 12);
	if (total == 0 || total > FK_STATE_SIZE_LIMIT)
		return false;
	std::vector<uint8_t> state(16 + (size_t)total);
	memcpy(&state[0], data, 12);
	state[12] = state[13] = state[14] = state[15] = 0xFF; // stored uncompressed below
	if (compressed == 0xFFFFFFFFu)
	{
		if (size - 16 != total)
			return false;
		memcpy(&state[16], data + 16, total);
	}
	else
	{
		if (compressed > size - 16)
			return false;
		uLongf outLen = total;
		if (uncompress(&state[16], &outLen, data + 16, compressed) != Z_OK || outLen != total)
			return false;
	}
	if (!ValidStateBody(&state[16], total))
		return false;

	// A movie cannot continue across a jump in emulator state. Close it first (its file is
	// complete), then start a new automatic segment after the load.
	const bool resumeAuto = FK_AutoMovieIsOwned();
	if (FCEUMOV_Mode(MOVIEMODE_RECORD | MOVIEMODE_PLAY | MOVIEMODE_FINISHED))
	{
		if (resumeAuto)
			FK_AutoMovieStop();
		else
		{
			FCEUI_StopMovie();
			FCEU_DispMessage("Movie stopped: the online session loaded a state.", 0);
		}
	}

	bool ok;
	{
		MovieHidden hidden;
		EMUFILE_MEMORY ms(&state);
		ok = FCEUSS_LoadFP(&ms, SSLOADPARAM_NOBACKUP);
	}
	if (ok && session.localPlayer != 1)
		FK_SaveMarkForeign();   // the state carries player 1's battery RAM
	if (ok && resumeAuto)
		FK_AutoMovieStart();
	return ok;
}

bool FK_SessionCaptureBattery(std::vector<uint8_t> &out)
{
	out.clear();
	if (!GameInfo)
		return false;
	std::vector<uint8_t> b;
	b.push_back('F'); b.push_back('K'); b.push_back('B'); b.push_back('1');
	if (GameInfo->type == GIT_FDS)
	{
		std::vector<uint8> disks;
		if (!FDS_ExportDisks(disks) || disks.size() > FK_BATTERY_SIZE_LIMIT)
			return false;
		b.push_back(2);
		b.push_back(1);
		for (int i = 0; i < 4; i++) b.push_back((uint8_t)(disks.size() >> (8 * i)));
		b.insert(b.end(), disks.begin(), disks.end());
		out.swap(b);
		return true;
	}
	if (GameInfo->type == GIT_NSF || !currCartInfo || !currCartInfo->battery || currCartInfo->SaveGame.empty())
		return true; // nothing to transfer
	if (currCartInfo->SaveGame.size() > 255)
		return false;
	b.push_back(1);
	b.push_back((uint8_t)currCartInfo->SaveGame.size());
	for (size_t i = 0; i < currCartInfo->SaveGame.size(); i++)
	{
		const CartInfo::SaveGame_t &g = currCartInfo->SaveGame[i];
		const uint32_t len = g.bufptr ? (uint32_t)g.buflen : 0;
		if (b.size() + len > FK_BATTERY_SIZE_LIMIT)
			return false;
		for (int k = 0; k < 4; k++) b.push_back((uint8_t)(len >> (8 * k)));
		if (len)
			b.insert(b.end(), g.bufptr, g.bufptr + len);
	}
	out.swap(b);
	return true;
}
bool FK_SessionCaptureBatteryCompact(std::vector<uint8_t> &out)
{
	out.clear();
	if (!GameInfo)
		return false;
	if (GameInfo->type != GIT_FDS)
		return FK_SessionCaptureBattery(out);
	std::vector<uint8> disks, original;
	if (!FDS_ExportDisks(disks) || !FDS_ExportOriginalDisks(original) || disks.size() != original.size() ||
		disks.size() % FK_FDS_SIDE_SIZE != 0)
		return FK_SessionCaptureBattery(out);   // full disks (type 2)
	std::vector<uint8_t> delta;
	FK_FdsDeltaEncode(&original[0], &disks[0], (uint8_t)(disks.size() / FK_FDS_SIDE_SIZE), delta);
	if (delta.size() > FK_BATTERY_SIZE_LIMIT)
		return false;
	out.push_back('F'); out.push_back('K'); out.push_back('B'); out.push_back('1');
	out.push_back(3);
	out.push_back(1);
	for (int i = 0; i < 4; i++) out.push_back((uint8_t)(delta.size() >> (8 * i)));
	out.insert(out.end(), delta.begin(), delta.end());
	return true;
}

bool FK_SessionApplyBattery(const uint8_t *data, size_t size)
{
	if (!GameInfo)
		return false;
	if (size == 0)
		return true; // player 1's game has no battery data
	if (!data || size < 6 || size > FK_BATTERY_SIZE_LIMIT + 6 + 4 * 255 || memcmp(data, "FKB1", 4))
		return false;
	const uint8_t type = data[4];
	const uint8_t count = data[5];
	size_t pos = 6;
	// Validate every block before changing anything.
	std::vector<std::pair<size_t, uint32_t> > blocks;
	for (unsigned i = 0; i < count; i++)
	{
		if (size - pos < 4)
			return false;
		const uint32_t len = Le32(data + pos);
		pos += 4;
		if (len > size - pos)
			return false;
		blocks.push_back(std::make_pair(pos, len));
		pos += len;
	}
	if (pos != size)
		return false;

	if (type == 2)
	{
		if (GameInfo->type != GIT_FDS || count != 1 || !FDS_ImportDisks(data + blocks[0].first, blocks[0].second))
			return false;
	}
	else if (type == 3)
	{
		// Player 1's changes against the original disk image (the same ROM on every peer).
		std::vector<uint8> original, disks;
		if (GameInfo->type != GIT_FDS || count != 1 || !FDS_ExportOriginalDisks(original) || original.empty() ||
			original.size() % FK_FDS_SIDE_SIZE != 0 ||
			!FK_FdsDeltaDecode(&original[0], (uint8_t)(original.size() / FK_FDS_SIDE_SIZE), data + blocks[0].first,
				blocks[0].second, disks) ||
			!FDS_ImportDisks(&disks[0], disks.size()))
			return false;
	}
	else if (type == 1)
	{
		if (GameInfo->type == GIT_FDS || GameInfo->type == GIT_NSF || !currCartInfo || !currCartInfo->battery ||
			currCartInfo->SaveGame.size() != count)
			return false;
		for (unsigned i = 0; i < count; i++)
		{
			const CartInfo::SaveGame_t &g = currCartInfo->SaveGame[i];
			if ((g.bufptr ? (uint32_t)g.buflen : 0) != blocks[i].second)
				return false;
		}
		for (unsigned i = 0; i < count; i++)
		{
			if (blocks[i].second)
				memcpy(currCartInfo->SaveGame[i].bufptr, data + blocks[i].first, blocks[i].second);
		}
	}
	else
		return false;
	FK_SaveMarkForeign();
	return true;
}
