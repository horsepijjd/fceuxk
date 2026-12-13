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
// All functions run on the emulation thread.

#ifndef FCEUXK_CHAT_H
#define FCEUXK_CHAT_H

#include <stdint.h>
#include <string>

#define FK_CHAT_MAX 240     // bytes of UTF-8 in one message

// Options (persisted by the drivers).
void FK_ChatSetShowOnScreen(bool show);     // live chat on screen (the prompt is always shown)
bool FK_ChatGetShowOnScreen(void);
void FK_ChatSetRecordToMovie(bool record);  // write chat lines into the movie being recorded
bool FK_ChatGetRecordToMovie(void);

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
// Local information line (display only, not recorded).
void FK_ChatSystem(const char *message);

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
