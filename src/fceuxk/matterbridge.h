// FCEUXK - Matterbridge API client (https://github.com/42wim/matterbridge, "api" gateway).
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from Snes9x++ matterbridge.cpp by the same author.
//
// Modes: offline play (the local player's chat goes to the bridge and bridge messages are shown
// and recorded), and native netplay host (the host relays every player's chat to the bridge and
// forwards bridge messages to the guests). Off during Kaillera and on native netplay guests.
// HTTP runs on a worker thread: WinHTTP on Windows, libcurl elsewhere (compiled out with
// FK_MatterbridgeSupported() == false if CMake did not find libcurl).
// The token is kept in memory only; URL and gateway are persisted by the drivers.

#ifndef FCEUXK_MATTERBRIDGE_H
#define FCEUXK_MATTERBRIDGE_H

#include <string>

enum FK_MatterbridgeMode
{
	FK_MATTERBRIDGE_OFF = 0,
	FK_MATTERBRIDGE_OFFLINE = 1,
	FK_MATTERBRIDGE_HOST = 2
};

struct FK_MatterbridgeConfig
{
	std::string url;       // http:// or https:// API base, e.g. http://127.0.0.1:4242
	std::string gateway;   // gateway name from matterbridge.toml
	std::string token;     // optional API token (memory only)
	FK_MatterbridgeConfig() : url("http://127.0.0.1:4242") {}
};

bool FK_MatterbridgeSupported(void);
// Checks URL, gateway and token syntax.
bool FK_MatterbridgeValidConfig(const FK_MatterbridgeConfig &config);

// The user's settings. Enabled means "use the bridge whenever the current mode allows it".
// Returns false (nothing changed) if enabling with an invalid config.
bool FK_MatterbridgeSetup(const FK_MatterbridgeConfig &config, bool enabled);
FK_MatterbridgeConfig FK_MatterbridgeGetConfig(void);
bool FK_MatterbridgeIsEnabledByUser(void);

// Mode allowed by the current session (offline, native host, or off).
FK_MatterbridgeMode FK_MatterbridgeCurrentMode(void);
// Starts/stops the worker so it runs in FK_MatterbridgeCurrentMode(); called every frame.
void FK_MatterbridgeUpdate(void);
void FK_MatterbridgeShutdown(void);

// True if the bridge is running in this mode. Thread-safe.
bool FK_MatterbridgeEnabled(FK_MatterbridgeMode mode);
std::string FK_MatterbridgeStatus(void);
void FK_MatterbridgeSend(FK_MatterbridgeMode mode, const char *name, const char *text);
// Next received line, "[Matterbridge] user: text".
bool FK_MatterbridgeReceive(FK_MatterbridgeMode mode, std::string &line);

#define FK_MATTERBRIDGE_PREFIX "[Matterbridge] "

#endif
