// FCEUXK - automatic movie recording (offline, native netplay, Kaillera).
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from the Snes9x++ Kaillera auto-record code by the same author.
//
// Movies are standard .fm2 files in FCEUX's movie directory, named
// "<game title> <YYYY-MM-DD HH-MM-SS>[ kaillera| netplay].fm2". Offline movies and the segments
// that follow a synchronized state load start from a savestate (so battery saves are untouched).
// Online games that start from a synchronized power-on (FK_AutoMovieStartAtPowerOn) record from
// that power-on: the header has no savestate, and carts with battery RAM carry it as "saveram"
// (player 1's save, as every peer applied it). FDS games keep the savestate there: an fm2 can
// carry FDS disk contents only inside a savestate (FCEUX's saveram covers cartridge save RAM,
// and playback keeps whatever disk data the playing emulator has loaded).
// Header comments: "author <P1, P2, ...>" (session player names, or the local nickname offline),
// and "kaillera server <label>" or "netplay <label>" from FK_SessionSetServerLabel.
// A movie the user started manually is never stopped or replaced by these functions, except by
// FK_SessionApplyState (a state jump cannot continue any movie; the movie is closed first).
// Empty automatic movies (no frames) are deleted when they stop.

#ifndef FCEUXK_AUTOMOVIE_H
#define FCEUXK_AUTOMOVIE_H

#include <string>

enum FK_AutoMovieKind
{
	FK_AUTOMOVIE_OFFLINE = 0,
	FK_AUTOMOVIE_NATIVE = 1,
	FK_AUTOMOVIE_KAILLERA = 2
};

void FK_AutoMovieSetEnabled(FK_AutoMovieKind kind, bool enabled);
bool FK_AutoMovieGetEnabled(FK_AutoMovieKind kind);
// Directory for automatic movies; "" (default) means FCEUX's movie directory.
void FK_AutoMovieSetDirectory(const std::string &dir);
std::string FK_AutoMovieGetDirectory(void);

// Starts an automatic movie for the current situation (offline, or the active session's kind)
// if that kind is enabled, a game is loaded and no manual movie is active. Transports call this
// after the session's initial synchronization (settings, battery, state). Returns true if a
// movie is now being recorded by this module.
bool FK_AutoMovieStart(void);
// Like FK_AutoMovieStart, right after FK_SessionPowerCycle (and the battery applied, before the
// first frame): the movie starts from this power-on (FROM_SAVERAM for carts with battery RAM,
// else FROM_POWERON) without power-cycling again. FDS games fall back to a savestate.
bool FK_AutoMovieStartAtPowerOn(void);
// Stops the automatic movie (if this module owns the current movie).
void FK_AutoMovieStop(void);
// Stop + start: a new file continuing from the current state.
bool FK_AutoMovieNewSegment(void);
// Native netplay: the "comment author" text of automatic movies while players join and leave
// mid-game (everyone who played, in order). "" uses FK_SessionAuthors(). Updates the header of
// a recording automatic movie; FK_SessionEnd does not clear it, the transport does.
void FK_AutoMovieSetAuthors(const std::string &authors);
// True if the movie being recorded was started by this module.
bool FK_AutoMovieIsOwned(void);
std::string FK_AutoMovieCurrentPath(void);

// Core hooks.
void FK_AutoMovieOnGameLoaded(void);   // schedules the offline movie for the first frame
void FK_AutoMovieOnGameClosed(void);
void FK_AutoMoviePoll(void);

#endif
