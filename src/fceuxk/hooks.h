// FCEUXK - calls from the FCEUX core into the FCEUXK modules. Drivers do not call these.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).

#ifndef FCEUXK_HOOKS_H
#define FCEUXK_HOOKS_H

#include <stdint.h>

void FK_HookGameLoaded(void);            // FCEUI_LoadGameVirtual, after a successful load
void FK_HookGameClosing(void);           // FCEU_CloseGame, before the cartridge is closed
void FK_HookGameClosed(void);            // FCEU_CloseGame, after the cartridge was closed
void FK_HookMoviePlaybackStarted(void);  // FCEUI_LoadMovie, playback started
void FK_HookMovieSubtitle(const char *text); // ProcessSubtitles: a subtitle appears during playback
void FK_HookPoll(void);                  // every FCEUI_Emulate call, paused or not
void FK_HookDraw(uint8_t *XBuf);         // FCEU_PutImage overlay (after AVI capture unless HUD recording)
void FK_HookShutdown(void);              // FCEUI_Kill
// Local pads were read for this frame (before the session exchange and movie recording).
void FK_HookLocalInput(uint8_t joy[4]);
// False while the chat prompt is open: hotkey actions must not run.
bool FK_HookEmuCommandsAllowed(void);
// True while native netplay re-simulates a frame after a rollback: FCEUI_Emulate then skips
// output (picture, sound, AVI/WAV), HUD, tool windows and script callbacks.
bool FK_HookSilentFrame(void);
// A visible frame was emulated (FCEUI_Emulate, before FCEU_PutImage). Tests only:
// FCEUXK_MOVIE_TRACE=<file> logs a RAM hash per frame of movie playback.
void FK_HookFrameDone(void);

#endif
