// FCEUXK - automatic movie recording.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from the Snes9x++ Kaillera auto-record code by the same author.

#include "automovie.h"
#include "session.h"
#include "chat.h"
#include "romcatalog.h"
#include "fsutil.h"

#include "../types.h"
#include "../fceu.h"
#include "../driver.h"
#include "../git.h"
#include "../cart.h"
#include "../file.h"
#include "../movie.h"
#include "../utils/xstring.h"

#include <string.h>
#include <time.h>

void FK_SessionInternalUi(bool allow);   // session.cpp
extern char FileBase[];                  // file.cpp

namespace
{
bool enabled[3] = { false, false, false };
std::string directory;
std::string ownedPath;
std::string authorsOverride;
bool pendingOffline = false;

FK_AutoMovieKind CurrentKind()
{
	switch (FK_SessionGetKind())
	{
	case FK_SESSION_NATIVE: return FK_AUTOMOVIE_NATIVE;
	case FK_SESSION_KAILLERA: return FK_AUTOMOVIE_KAILLERA;
	default: return FK_AUTOMOVIE_OFFLINE;
	}
}

std::string MovieDirectory()
{
	return directory.empty() ? FCEU_GetPath(FCEUMKF_MOVIE) : directory;
}

std::string MakePath(FK_AutoMovieKind kind)
{
	FK_LoadedRom rom;
	std::string title;
	if (FK_RomGetLoaded(&rom, false))
		title = rom.entry.title;
	if (title.empty())
		title = FileBase;
	char stamp[32] = "0000-00-00 00-00-00";
	time_t now = time(NULL);
	struct tm *local = localtime(&now);
	if (local)
		strftime(stamp, sizeof(stamp), "%Y-%m-%d %H-%M-%S", local);
	std::string base = FK_SanitizeFileName(title) + " " + stamp;
	if (kind == FK_AUTOMOVIE_KAILLERA)
		base += " kaillera";
	else if (kind == FK_AUTOMOVIE_NATIVE)
		base += " netplay";
	const std::string dir = MovieDirectory();
	if (!dir.empty())
		FK_MakeDirectory(dir);   // fails harmlessly if it exists
	std::string path = FK_PathJoin(dir, base + ".fm2");
	for (int i = 2; FK_FileExists(path) && i < 1000; i++)
	{
		char suffix[16];
		snprintf(suffix, sizeof(suffix), " (%d)", i);
		path = FK_PathJoin(dir, base + suffix + ".fm2");
	}
	return path;
}
}
void FK_AutoMovieSetEnabled(FK_AutoMovieKind kind, bool on)
{
	if (kind >= FK_AUTOMOVIE_OFFLINE && kind <= FK_AUTOMOVIE_KAILLERA)
		enabled[kind] = on;
}

bool FK_AutoMovieGetEnabled(FK_AutoMovieKind kind)
{
	return kind >= FK_AUTOMOVIE_OFFLINE && kind <= FK_AUTOMOVIE_KAILLERA && enabled[kind];
}

void FK_AutoMovieSetDirectory(const std::string &dir) { directory = dir; }
std::string FK_AutoMovieGetDirectory(void) { return directory; }

bool FK_AutoMovieIsOwned(void)
{
	return !ownedPath.empty() && FCEUMOV_Mode(MOVIEMODE_RECORD) && curMovieFilename == ownedPath;
}

std::string FK_AutoMovieCurrentPath(void)
{
	return FK_AutoMovieIsOwned() ? ownedPath : std::string();
}

namespace
{
bool StartMovie(bool atPowerOn)
{
	pendingOffline = false;
	const FK_AutoMovieKind kind = CurrentKind();
	if (!enabled[kind] || !GameInfo || GameInfo->type == GIT_NSF)
		return false;
	if (FK_AutoMovieIsOwned())
		FK_AutoMovieStop();
	if (!FCEUMOV_Mode(MOVIEMODE_INACTIVE))
		return false;   // the user's own movie (or TAS Editor) wins

	// From the synchronized power-on: FCEUX's playback powers on with the movie's RAM init
	// option and seed, clears the save RAM and writes the movie's saveram back, which is what
	// FK_SessionPowerCycle did on every peer. FDS disk contents only fit in a savestate.
	EMOVIE_FLAG flags = MOVIE_FLAG_NONE;
	if (atPowerOn && GameInfo->type != GIT_FDS)
	{
		const bool battery = currCartInfo && currCartInfo->battery && !currCartInfo->SaveGame.empty();
		flags = (EMOVIE_FLAG)((battery ? MOVIE_FLAG_FROM_SAVERAM : MOVIE_FLAG_FROM_POWERON) | MOVIE_FLAG_FK_ALREADY_POWERED);
	}

	const std::string path = MakePath(kind);
	std::string author = !authorsOverride.empty() ? authorsOverride :
		FK_SessionActive() ? FK_SessionAuthors() : FK_GetNetplayNickname();
	FK_SessionInternalUi(true);   // the session blocks FCEUI_RECORDMOVIE for the user only
	FCEUI_SaveMovie(path.c_str(), flags, mbstowcs(author));
	FK_SessionInternalUi(false);
	if (!FCEUMOV_Mode(MOVIEMODE_RECORD) || curMovieFilename != path)
		return false;
	ownedPath = path;

	const std::string label = FK_SessionGetServerLabel();
	if (!label.empty())
	{
		const std::string comment = (kind == FK_AUTOMOVIE_KAILLERA ? "kaillera server " : "netplay ") + label;
		currMovieData.comments.push_back(mbstowcs(comment));
		FCEUMOV_RedumpRecordingMovie();   // the header was written by FCEUI_SaveMovie already
	}
	return true;
}
}

bool FK_AutoMovieStart(void)
{
	return StartMovie(false);
}

bool FK_AutoMovieStartAtPowerOn(void)
{
	return StartMovie(FK_SessionActive());
}

void FK_AutoMovieStop(void)
{
	pendingOffline = false;
	if (!FK_AutoMovieIsOwned())
	{
		ownedPath.clear();
		return;
	}
	const bool empty = currMovieData.records.empty();
	const std::string path = ownedPath;
	ownedPath.clear();
	FCEUI_StopMovie();
	if (empty)
		FK_DeleteFile(path);
}

bool FK_AutoMovieNewSegment(void)
{
	if (!FK_AutoMovieIsOwned())
		return FK_AutoMovieStart();
	FK_AutoMovieStop();
	return FK_AutoMovieStart();
}

void FK_AutoMovieSetAuthors(const std::string &authors)
{
	if (authors == authorsOverride)
		return;
	authorsOverride = authors;
	if (!FK_AutoMovieIsOwned())
		return;
	const std::string text = !authors.empty() ? authors : FK_SessionActive() ? FK_SessionAuthors() : FK_GetNetplayNickname();
	const std::wstring comment = L"author " + mbstowcs(text);
	std::vector<std::wstring> &comments = currMovieData.comments;
	size_t i = 0;
	while (i < comments.size() && comments[i].compare(0, 7, L"author ") != 0)
		i++;
	if (i < comments.size())
		comments[i] = comment;
	else
		comments.insert(comments.begin(), comment);
	FCEUMOV_RedumpRecordingMovie();
}

void FK_AutoMovieOnGameLoaded(void)
{
	ownedPath.clear();
	// Wait for the first frame: command-line or drag-and-drop movies are opened right after the
	// game loads, and those must win.
	pendingOffline = !FK_SessionActive() && enabled[FK_AUTOMOVIE_OFFLINE];
}

void FK_AutoMovieOnGameClosed(void)
{
	pendingOffline = false;
	ownedPath.clear();
}

void FK_AutoMoviePoll(void)
{
	if (pendingOffline)
	{
		pendingOffline = false;
		if (!FK_SessionActive())
			FK_AutoMovieStart();
	}
}
