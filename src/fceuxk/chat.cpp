// FCEUXK - chat: log, on-screen display, ">_" prompt, routing and movie subtitles.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from the Snes9x++ chat and chat input code by the same author.

#include "chat.h"
#include "session.h"
#include "matterbridge.h"

#include "../types.h"
#include "../fceu.h"
#include "../driver.h"
#include "../drawing.h"
#include "../video.h"
#include "../palette.h"
#include "../movie.h"

#include <chrono>
#include <deque>
#include <stdio.h>
#include <string.h>
#include <vector>

void FCEUMOV_RedumpRecordingMovie(void);   // movie.cpp (FCEUXK)
int DrawTextCharWidth(uint8 ch);           // drawing.cpp (FCEUXK)

namespace
{
const int kLineLife = 600;       // drawn frames a chat line stays (~10 s)
const int kFadeFrames = 40;
const size_t kMaxLines = 6;
const int kTextWidth = 248;      // pixels available for one line
const int kFlushDelayMs = 2000;  // rewrite the movie this long after the last chat line

struct Line
{
	std::string text;            // displayable ASCII
	int age;
};

bool showOnScreen = true;
bool recordToMovie = true;
FK_ChatSender sender = NULL;
void *senderUser = NULL;
bool senderEchoes = false;     // the transport returns sent lines through FK_ChatReceive
FK_ChatHotkeyFn hotkeyFn = NULL;
void *hotkeyUser = NULL;

std::deque<Line> lines;
bool promptActive = false;
std::string promptText;
unsigned drawTick = 0;
bool moviePending = false;
std::chrono::steady_clock::time_point lastChat;

// Control characters become spaces; the text is cut to limit bytes without splitting UTF-8.
std::string Clean(const char *text, size_t limit)
{
	std::string out;
	if (!text)
		return out;
	for (const char *p = text; *p; p++)
	{
		unsigned char c = (unsigned char)*p;
		out += (c < 0x20 || c == 0x7f) ? ' ' : (char)c;
	}
	if (out.size() > limit)
	{
		size_t cut = limit;
		while (cut && ((unsigned char)out[cut] & 0xC0) == 0x80)
			cut--;
		out.resize(cut);
	}
	return out;
}

bool HasContent(const std::string &s)
{
	return s.find_first_not_of(' ') != std::string::npos;
}
// The FCEUX font covers ASCII 32-126; every other code point is shown as '?'.
std::string Displayable(const std::string &utf8)
{
	std::string out;
	for (size_t i = 0; i < utf8.size(); i++)
	{
		unsigned char c = (unsigned char)utf8[i];
		if (c < 0x80)
			out += (c >= 0x20 && c < 0x7f) ? (char)c : ' ';
		else if ((c & 0xC0) != 0x80)
			out += '?';   // lead byte of a multibyte character; continuation bytes are skipped
	}
	return out;
}

int TextWidth(const std::string &s)
{
	int w = 0;
	for (size_t i = 0; i < s.size(); i++)
		w += DrawTextCharWidth((uint8)s[i]);
	return w;
}

// Splits text at word boundaries into lines no wider than width pixels.
void Wrap(const std::string &text, int width, std::vector<std::string> &out)
{
	std::string rest = text;
	while (!rest.empty())
	{
		if (TextWidth(rest) <= width)
		{
			out.push_back(rest);
			return;
		}
		size_t fit = 0;
		int w = 0;
		while (fit < rest.size() && w + DrawTextCharWidth((uint8)rest[fit]) <= width)
			w += DrawTextCharWidth((uint8)rest[fit++]);
		if (fit == 0)
			fit = 1;
		size_t cut = rest.rfind(' ', fit);
		if (cut == std::string::npos || cut == 0)
			cut = fit;              // one long word: break inside it
		out.push_back(rest.substr(0, cut));
		size_t next = rest.find_first_not_of(' ', cut);
		rest = next == std::string::npos ? std::string() : rest.substr(next);
	}
}

void Show(const std::string &utf8)
{
	std::vector<std::string> wrapped;
	Wrap(Displayable(utf8), kTextWidth, wrapped);
	for (size_t i = 0; i < wrapped.size(); i++)
	{
		Line l;
		l.text = (i ? "  " : "") + wrapped[i];
		l.age = 0;
		lines.push_back(l);
	}
	while (lines.size() > 32)
		lines.pop_front();
}

// Adds "subtitle <frame> <line>" to the movie being recorded.
void Record(const std::string &line)
{
	if (!recordToMovie || !FCEUMOV_Mode(MOVIEMODE_RECORD) || !HasContent(line))
		return;
	char frame[16];
	snprintf(frame, sizeof(frame), "%d ", currFrameCounter);
	currMovieData.subtitles.push_back(frame + line);
	LoadSubtitles(currMovieData);   // keeps FCEUX's subtitle frame table in step
	moviePending = true;
	lastChat = std::chrono::steady_clock::now();
}
}
void FK_ChatSetShowOnScreen(bool show) { showOnScreen = show; }
bool FK_ChatGetShowOnScreen(void) { return showOnScreen; }
void FK_ChatSetRecordToMovie(bool record) { recordToMovie = record; }
bool FK_ChatGetRecordToMovie(void) { return recordToMovie; }

void FK_ChatSetSender(FK_ChatSender fn, void *user)
{
	sender = fn;
	senderUser = user;
	senderEchoes = false;
}

void FK_ChatSetSenderEchoes(bool echoes)
{
	senderEchoes = echoes && sender != NULL;
}

std::string FK_ChatLocalName(void)
{
	std::string name;
	if (FK_SessionActive())
		name = FK_SessionGetPlayerName(FK_SessionLocalPlayer());
	if (name.empty())
		name = FK_GetNetplayNickname();
	if (name.empty())
	{
		char tmp[16];
		snprintf(tmp, sizeof(tmp), "Player %d", FK_SessionActive() && FK_SessionLocalPlayer() ? FK_SessionLocalPlayer() : 1);
		name = tmp;
	}
	return name;
}

void FK_ChatReceive(int player, const char *name, const char *message)
{
	const std::string text = Clean(message, FK_CHAT_MAX);
	if (!HasContent(text))
		return;
	std::string who = Clean(name, FK_NAME_MAX);
	if (who.empty() && player >= 1 && player <= FK_MAX_PLAYERS)
		who = FK_SessionGetPlayerName(player);
	if (who.empty() && player >= 1 && player <= FK_MAX_PLAYERS)
	{
		char tmp[16];
		snprintf(tmp, sizeof(tmp), "Player %d", player);
		who = tmp;
	}
	const std::string line = who.empty() ? text : who + ": " + text;
	if (showOnScreen)
		Show(line);
	Record(line);
	// Lines that came from Matterbridge (forwarded by the host) are not sent back to it.
	if (FK_MatterbridgeEnabled(FK_MATTERBRIDGE_HOST) && who.compare(0, strlen(FK_MATTERBRIDGE_PREFIX), FK_MATTERBRIDGE_PREFIX) != 0)
		FK_MatterbridgeSend(FK_MATTERBRIDGE_HOST, who.c_str(), text.c_str());
}

void FK_ChatSystem(const char *message)
{
	const std::string text = Clean(message, 512);
	if (HasContent(text))
		Show(text);
}

bool FK_ChatAvailable(void)
{
	if (!GameInfo)
		return false;
	if (FK_SessionActive() && sender)
		return true;
	if (recordToMovie && FCEUMOV_Mode(MOVIEMODE_RECORD))
		return true;
	return !FK_SessionActive() && FK_MatterbridgeEnabled(FK_MATTERBRIDGE_OFFLINE);
}

bool FK_ChatSubmit(const char *message)
{
	const std::string text = Clean(message, FK_CHAT_MAX);
	if (!HasContent(text) || !GameInfo)
		return false;
	const std::string name = FK_ChatLocalName();
	if (FK_SessionActive() && sender)
	{
		if (!sender(name.c_str(), text.c_str(), senderUser))
		{
			FK_ChatSystem("Chat could not be sent.");
			return false;
		}
		if (senderEchoes)
			return true;  // shown and recorded when the transport delivers it back
		const std::string line = name + ": " + text;
		if (showOnScreen)
			Show(line);   // local echo
		Record(line);
		if (FK_MatterbridgeEnabled(FK_MATTERBRIDGE_HOST))
			FK_MatterbridgeSend(FK_MATTERBRIDGE_HOST, name.c_str(), text.c_str());
		return true;
	}
	bool used = false;
	if (!FK_SessionActive() && FK_MatterbridgeEnabled(FK_MATTERBRIDGE_OFFLINE))
	{
		FK_MatterbridgeSend(FK_MATTERBRIDGE_OFFLINE, name.c_str(), text.c_str());
		used = true;
	}
	if (recordToMovie && FCEUMOV_Mode(MOVIEMODE_RECORD))
	{
		Record(text);    // offline lines are recorded as the bare message
		used = true;
	}
	if (used && showOnScreen)
		Show(text);
	else
		FK_ChatSystem("Chat needs an online game, a movie recording or Matterbridge.");
	return used;
}
bool FK_ChatPromptOpen(void)
{
	if (!FK_ChatAvailable())
	{
		FCEU_DispMessage("Chat needs an online game, a movie recording or Matterbridge.", 0);
		return false;
	}
	promptActive = true;
	promptText.clear();
	drawTick = 0;   // start with the cursor visible
	return true;
}

void FK_ChatPromptClose(void)
{
	promptActive = false;
	promptText.clear();
}

bool FK_ChatPromptActive(void) { return promptActive; }

void FK_ChatPromptChar(uint32_t cp)
{
	if (!promptActive || cp < 0x20 || cp == 0x7f || (cp >= 0x80 && cp < 0xA0) || cp > 0x10FFFF ||
		(cp >= 0xD800 && cp <= 0xDFFF))
		return;
	char buf[4];
	size_t n;
	if (cp < 0x80) { buf[0] = (char)cp; n = 1; }
	else if (cp < 0x800) { buf[0] = (char)(0xC0 | (cp >> 6)); buf[1] = (char)(0x80 | (cp & 63)); n = 2; }
	else if (cp < 0x10000)
	{
		buf[0] = (char)(0xE0 | (cp >> 12)); buf[1] = (char)(0x80 | ((cp >> 6) & 63));
		buf[2] = (char)(0x80 | (cp & 63)); n = 3;
	}
	else
	{
		buf[0] = (char)(0xF0 | (cp >> 18)); buf[1] = (char)(0x80 | ((cp >> 12) & 63));
		buf[2] = (char)(0x80 | ((cp >> 6) & 63)); buf[3] = (char)(0x80 | (cp & 63)); n = 4;
	}
	if (promptText.size() + n <= FK_CHAT_MAX)
		promptText.append(buf, n);
}

void FK_ChatPromptBackspace(void)
{
	while (!promptText.empty())
	{
		const unsigned char c = (unsigned char)promptText[promptText.size() - 1];
		promptText.erase(promptText.size() - 1);
		if ((c & 0xC0) != 0x80)
			break;   // removed a whole character
	}
}

void FK_ChatPromptClear(void) { promptText.clear(); }

void FK_ChatPromptEnter(void)
{
	if (!promptActive)
		return;
	const std::string text = promptText;
	FK_ChatPromptClose();
	FK_ChatSubmit(text.c_str());
}

void FK_ChatPromptEscape(void) { FK_ChatPromptClose(); }

std::string FK_ChatPromptText(void) { return promptText; }

void FK_ChatSetHotkeyHandler(FK_ChatHotkeyFn fn, void *user)
{
	hotkeyFn = fn;
	hotkeyUser = user;
}

void FK_ChatHotkey(void)
{
	if (promptActive)
		return;
	if (hotkeyFn)
		hotkeyFn(hotkeyUser);
	else
		FK_ChatPromptOpen();
}
void FK_ChatDraw(uint8_t *XBuf)
{
	if (!XBuf)
		return;
	drawTick++;
	for (size_t i = 0; i < lines.size(); i++)
	{
		if (lines[i].age < kLineLife)
			lines[i].age++;
	}

	// Newest line lowest, just above FCEUX's own message line (20 lines from the bottom).
	int row = 0;
	for (size_t i = lines.size(); i-- > 0 && row < (int)kMaxLines;)
	{
		const Line &l = lines[i];
		const bool visible = (showOnScreen && l.age < kLineLife) || promptActive;
		if (!visible)
			break;
		const int left = kLineLife - l.age;
		int color = FCEU_GUI_WHITE;
		if (!promptActive)
		{
			if (left <= kFadeFrames) color = FCEU_GUI_TEXT_FADE1;
			if (left <= kFadeFrames * 4 / 5) color = FCEU_GUI_TEXT_FADE2;
			if (left <= kFadeFrames * 3 / 5) color = FCEU_GUI_TEXT_FADE3;
			if (left <= kFadeFrames * 2 / 5) color = FCEU_GUI_TEXT_FADE4;
			if (left <= kFadeFrames / 5) color = FCEU_GUI_TEXT_FADE5;
		}
		const int y = 30 + 9 * row;
		if (FSettings.LastSLine - y < FSettings.FirstSLine)
			break;
		uint8 *t = XBuf + FCEU_TextScanlineOffsetFromBottom(y) + 1;
		DrawTextTrans(ClipSidesOffset + t, 256, (uint8 *)l.text.c_str(), (uint8)color);
		row++;
	}

	if (promptActive)
	{
		// ZSNES style: ">" then the text and a blinking "_" cursor (on for 16 frames, off for 16).
		const std::string cursor = (drawTick / 16) % 2 == 0 ? "_" : " ";
		std::string shown = Displayable(promptText);
		while (!shown.empty() && TextWidth(">" + shown + "_") > kTextWidth)
			shown.erase(0, 1);   // keep the end of a long message in view
		const std::string text = ">" + shown + cursor;
		uint8 *t = XBuf + FCEU_TextScanlineOffsetFromBottom(10) + 1;
		if (t >= XBuf)
			DrawTextTrans(ClipSidesOffset + t, 256, (uint8 *)text.c_str(), FCEU_GUI_WHITE);
	}
}

void FK_ChatFlushMovie(void)
{
	if (!moviePending)
		return;
	moviePending = false;
	if (FCEUMOV_Mode(MOVIEMODE_RECORD))
		FCEUMOV_RedumpRecordingMovie();
}

void FK_ChatPoll(void)
{
	if (moviePending)
	{
		if (!FCEUMOV_Mode(MOVIEMODE_RECORD))
			moviePending = false;   // stopping the recording wrote the whole file already
		else if (std::chrono::steady_clock::now() - lastChat >= std::chrono::milliseconds(kFlushDelayMs))
			FK_ChatFlushMovie();
	}

	// Lines from Matterbridge ("[Matterbridge] user: text").
	std::string line;
	for (int i = 0; i < 4; i++)
	{
		FK_MatterbridgeMode mode = FK_MatterbridgeEnabled(FK_MATTERBRIDGE_HOST) ? FK_MATTERBRIDGE_HOST : FK_MATTERBRIDGE_OFFLINE;
		if (!FK_MatterbridgeReceive(mode, line))
			break;
		if (mode == FK_MATTERBRIDGE_HOST && sender && senderEchoes)
		{
			// Native netplay: the line reaches every peer (and this one) at the same frame.
			const size_t colon = line.find(": ");
			if (colon != std::string::npos)
				sender(line.substr(0, colon).c_str(), line.substr(colon + 2).c_str(), senderUser);
			continue;
		}
		if (showOnScreen)
			Show(line);
		Record(line);
		if (mode == FK_MATTERBRIDGE_HOST && sender)
		{
			// Forward to the guests as "[Matterbridge] user": "text".
			const size_t colon = line.find(": ");
			if (colon != std::string::npos)
				sender(line.substr(0, colon).c_str(), line.substr(colon + 2).c_str(), senderUser);
		}
	}
}

void FK_ChatOnSessionChanged(void)
{
	FK_ChatPromptClose();
}

void FK_ChatOnGameClosed(void)
{
	FK_ChatPromptClose();
	moviePending = false;
}
