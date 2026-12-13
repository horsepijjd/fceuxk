// FCEUXK - chat: log, on-screen display, ZSNES-style ">_" prompt, routing and movie subtitles.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
//
// Routing:
//  * online (a transport registered a sender): the message goes to the sender and is echoed
//    locally as "<nick>: <message>"; the native netplay host also relays it to Matterbridge.
//  * offline: the bare message goes to the movie being recorded and to Matterbridge.
// Recording: each line becomes a standard "subtitle <frame> <text>" entry of the .fm2 being
// recorded. FCEUX writes the header once, so the movie file is rewritten two seconds after the
// last chat line and when recording stops; old FCEUX versions play these movies and show the
// chat as subtitles. Text is UTF-8; the on-screen font shows non-ASCII characters as '?'.
// Transcript: every chat, Matterbridge and system line (lobby and game, native netplay, Kaillera,
// offline) and, during movie playback, the recorded subtitles are also kept in a numbered
// history that the drivers' Chat window reads (FK_ChatHistory*).
// All functions run on the emulation thread, except the FK_ChatHistory* functions and the
// window option, which may be called from any thread.

#ifndef FCEUXK_CHAT_H
#define FCEUXK_CHAT_H

#include <stdint.h>
#include <string>
#include <vector>

#define FK_CHAT_MAX 240     // bytes of UTF-8 in one message

// Options (persisted by the drivers).
void FK_ChatSetShowOnScreen(bool show);     // live chat on screen (the prompt is always shown)
bool FK_ChatGetShowOnScreen(void);
void FK_ChatSetRecordToMovie(bool record);  // write chat lines into the movie being recorded
bool FK_ChatGetRecordToMovie(void);
// Open the drivers' Chat window when a native netplay session starts (lobby). Any thread.
void FK_ChatSetAutoOpenWindow(bool open);
bool FK_ChatGetAutoOpenWindow(void);

// Transcript. Lines are numbered from 1 in the order they were added; the oldest are dropped
// beyond FK_CHAT_HISTORY_MAX. Thread-safe (Qt reads it on the GUI thread while the emulator
// thread adds lines).
#define FK_CHAT_HISTORY_MAX 1000
enum FK_ChatLineKind
{
	FK_CHAT_LINE_CHAT = 0,   // "<nick>: <message>", or the bare message offline
	FK_CHAT_LINE_SYSTEM,     // information (joins, game start and end, errors)
	FK_CHAT_LINE_MOVIE       // a subtitle of the movie being played back
};
struct FK_ChatHistoryLine
{
	uint64_t seq;
	FK_ChatLineKind kind;
	std::string text;        // UTF-8, no control characters
};
// Adds a line to the transcript only (not shown on screen, not recorded). Any thread.
void FK_ChatLog(FK_ChatLineKind kind, const char *text);
// Sequence number of the newest line, 0 if none: changes whenever a line is added. Any thread.
uint64_t FK_ChatHistoryChangeCount(void);
// Appends the kept lines numbered above `after` to out, oldest first. Any thread.
void FK_ChatHistoryRead(uint64_t after, std::vector<FK_ChatHistoryLine> &out);

// Transport side. The sender returns false if the message could not be sent. It receives the
// local player's messages and, on a native netplay host, lines arriving from Matterbridge
// (name "[Matterbridge] user") so they can be forwarded to the guests. NULL removes it.
typedef bool (*FK_ChatSender)(const char *name, const char *message, void *user);
void FK_ChatSetSender(FK_ChatSender fn, void *user);
// The transport delivers every sent line (the local player's and forwarded Matterbridge lines)
// back through FK_ChatReceive, at the same frame on every peer (native netplay). The core then
// does not echo or record sent lines itself. Reset by FK_ChatSetSender.
void FK_ChatSetSenderEchoes(bool echoes);
// A chat message from player 1-4 (0 = server or system) arrived from the network.
// Name and message are cleaned and cut to FK_NAME_MAX / FK_CHAT_MAX bytes.
void FK_ChatReceive(int player, const char *name, const char *message);
// Local information line (display and transcript, not recorded).
void FK_ChatSystem(const char *message);
// Native netplay lobby chat ("<nick>: <message>"): transcript, and on screen if a game is open.
void FK_ChatLobby(const char *line);

// Sends a message typed by the local user (routing above). False if it went nowhere.
bool FK_ChatSubmit(const char *message);
// True if a typed message would go somewhere (online session, movie recording with chat
// recording on, or offline Matterbridge).
bool FK_ChatAvailable(void);
// The local player's name for chat and movies.
std::string FK_ChatLocalName(void);

// Prompt, for drivers. While FK_ChatPromptActive() is true the driver sends typed characters here
// and must not pass keys to the game or hotkeys (the core also zeroes local pads and skips
// FCEUI_HandleEmuCommands actions).
bool FK_ChatPromptOpen(void);          // false (with a message) if chat is not available
void FK_ChatPromptClose(void);
bool FK_ChatPromptActive(void);
void FK_ChatPromptChar(uint32_t codepoint);  // Unicode code point; control characters ignored
void FK_ChatPromptBackspace(void);           // removes the last character
void FK_ChatPromptClear(void);
void FK_ChatPromptEnter(void);               // sends and closes
void FK_ChatPromptEscape(void);              // cancels
std::string FK_ChatPromptText(void);

// Chat hotkey (EMUCMD_FK_CHAT). Drivers may install a handler, e.g. to swallow the character
// produced by the hotkey itself; the default opens the prompt.
typedef void (*FK_ChatHotkeyFn)(void *user);
void FK_ChatSetHotkeyHandler(FK_ChatHotkeyFn fn, void *user);
void FK_ChatHotkey(void);

// Core hooks.
void FK_ChatDraw(uint8_t *XBuf);
void FK_ChatPoll(void);
void FK_ChatOnSessionChanged(void);
void FK_ChatOnGameClosed(void);
void FK_ChatFlushMovie(void);                // rewrite the movie now if chat is pending

#endif
