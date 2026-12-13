// FCEUXK Kaillera directory: Kaillera Reborn master server list and waiting games (HTTPS via
// libcurl, optional), and the local address book of favorite servers and peers.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from Snes9x++ kaillera/directory.cpp and kaillera/browser.h (same author).

#ifndef FCEUXK_KAILLERA_DIRECTORY_H
#define FCEUXK_KAILLERA_DIRECTORY_H

#include "native.h"

#include <string>
#include <vector>

struct FK_KNDirectory
{
	std::vector<FK_KNListing> entries;
	std::string error;   // "" on success
};

// False when the build has no libcurl (FCEUXK_HAVE_CURL); the requests then fail with an error.
bool FK_KNDirectorySupported(void);
// Starts a background download (one per list). False if one is already running.
bool FK_KNRequestDirectory(bool waitingGames);
// True once the download finished; the result is moved to out.
bool FK_KNReadDirectory(bool waitingGames, FK_KNDirectory &out);
// Parses a response body (exposed for tests). At most 1000 entries; hosts and ports validated.
std::vector<FK_KNListing> FK_KNParseDirectory(const std::string &body, bool waitingGames);

// Address book: "<dir>/kaillera-servers.conf", one "server|peer<TAB>name<TAB>host<TAB>port" per line.
struct FK_KNAddress
{
	std::string name, host;
	int port;
	bool peer;
	FK_KNAddress() : port(0), peer(false) {}
};
std::vector<FK_KNAddress> FK_KNReadAddresses(const std::string &dir);
bool FK_KNSaveAddresses(const std::string &dir, const std::vector<FK_KNAddress> &entries);

#endif
