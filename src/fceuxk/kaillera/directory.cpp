// FCEUXK Kaillera directory (Kaillera Reborn lists over HTTPS) and address book.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from Snes9x++ kaillera/directory.cpp and kaillera/browser.h (same author).

#include "directory.h"
#include "../fsutil.h"
#include "../version.h"

#include <chrono>
#include <future>
#include <sstream>
#include <stdlib.h>
#include <utility>

#ifdef FCEUXK_HAVE_CURL
#include <curl/curl.h>
#endif

namespace
{
const size_t kMaxListBytes = 1024 * 1024;
std::future<FK_KNDirectory> requests[2];

std::vector<std::string> Fields(const std::string &line, char separator)
{
	std::vector<std::string> result;
	for (size_t pos = 0; pos <= line.size();)
	{
		const size_t end = line.find(separator, pos);
		result.push_back(line.substr(pos, end - pos));
		if (end == std::string::npos)
			break;
		pos = end + 1;
	}
	return result;
}

bool ParsePort(const std::string &text, int *port)
{
	if (text.empty() || text.size() > 5)
		return false;
	int value = 0;
	for (size_t i = 0; i < text.size(); i++)
	{
		if (text[i] < '0' || text[i] > '9')
			return false;
		value = value * 10 + (text[i] - '0');
	}
	if (value < 1 || value > 65535)
		return false;
	*port = value;
	return true;
}

bool ValidHost(const std::string &host)
{
	return !host.empty() && host.size() <= 253 &&
		host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") == std::string::npos;
}

bool Endpoint(const std::string &address, FK_KNListing &entry)
{
	const size_t colon = address.find(':');
	if (colon == std::string::npos || colon == 0)
		return false;
	const std::string host = address.substr(0, colon);
	int port = 0;
	if (!ValidHost(host) || !ParsePort(address.substr(colon + 1), &port))
		return false;
	entry.host = host;
	entry.port = port;
	return true;
}

#ifdef FCEUXK_HAVE_CURL
size_t Receive(char *data, size_t size, size_t count, void *context)
{
	std::string &body = *static_cast<std::string *>(context);
	const size_t bytes = size * count;
	if (bytes > kMaxListBytes - body.size())
		return 0;
	body.append(data, bytes);
	return bytes;
}
#endif

FK_KNDirectory Fetch(bool waitingGames)
{
	FK_KNDirectory result;
#ifdef FCEUXK_HAVE_CURL
	static const CURLcode initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
	if (initialized != CURLE_OK)
	{
		result.error = curl_easy_strerror(initialized);
		return result;
	}
	CURL *handle = curl_easy_init();
	if (!handle)
	{
		result.error = "Unable to initialize HTTPS.";
		return result;
	}
	std::string body;
	curl_easy_setopt(handle, CURLOPT_URL, waitingGames
		? "https://kaillerareborn.2manygames.fr/game_list.php"
		: "https://kaillerareborn.2manygames.fr/server_list.php");
	curl_easy_setopt(handle, CURLOPT_USERAGENT, FCEUXK_NAME "/" FCEUXK_VERSION_STRING);
	curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT_MS, 3000L);
	curl_easy_setopt(handle, CURLOPT_TIMEOUT_MS, 6000L);
	curl_easy_setopt(handle, CURLOPT_FAILONERROR, 1L);
#if LIBCURL_VERSION_NUM >= 0x075500
	curl_easy_setopt(handle, CURLOPT_PROTOCOLS_STR, "https");
#endif
	curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, Receive);
	curl_easy_setopt(handle, CURLOPT_WRITEDATA, &body);
	const CURLcode code = curl_easy_perform(handle);
	curl_easy_cleanup(handle);
	if (code != CURLE_OK)
	{
		result.error = curl_easy_strerror(code);
		return result;
	}
	result.entries = FK_KNParseDirectory(body, waitingGames);
	if (result.entries.empty() && body.find_first_not_of(" \r\n\t") != std::string::npos)
		result.error = "The directory returned an unrecognized list.";
#else
	(void)waitingGames;
	result.error = "The Kaillera directory needs libcurl, which this build does not have.";
#endif
	return result;
}

std::string Clean(const std::string &s)
{
	std::string out;
	for (size_t i = 0; i < s.size() && out.size() < 200; i++)
		out += (s[i] == '\t' || s[i] == '\r' || s[i] == '\n') ? ' ' : s[i];
	return out;
}
}

std::vector<FK_KNListing> FK_KNParseDirectory(const std::string &body, bool waitingGames)
{
	std::vector<FK_KNListing> listings;
	std::istringstream stream(body.substr(0, kMaxListBytes));
	std::string line, server;
	while (std::getline(stream, line) && listings.size() < 1000)
	{
		if (!line.empty() && line[line.size() - 1] == '\r')
			line.erase(line.size() - 1);
		if (line.empty())
			continue;
		if (waitingGames)
		{
			// name|host:port|owner|emulator|players|server|location, repeated
			const std::vector<std::string> row = Fields(line, '|');
			for (size_t i = 0; i + 6 < row.size() && listings.size() < 1000; i += 7)
			{
				FK_KNListing entry;
				if (row[i].empty() || !Endpoint(row[i + 1], entry))
					continue;
				entry.name = row[i];
				entry.owner = row[i + 2];
				entry.emulator = row[i + 3];
				entry.users = row[i + 4];
				entry.server = row[i + 5];
				entry.location = row[i + 6];
				listings.push_back(entry);
			}
		}
		else
		{
			// server name line, then host:port;users;games;version;location
			const std::vector<std::string> row = Fields(line, ';');
			FK_KNListing entry;
			if (row.size() >= 5 && !server.empty() && Endpoint(row[0], entry))
			{
				entry.name = server;
				entry.users = row[1];
				entry.games = row[2];
				entry.version = row[3];
				entry.location = row[4];
				listings.push_back(entry);
				server.clear();
			}
			else
				server = line;
		}
	}
	return listings;
}

bool FK_KNDirectorySupported(void)
{
#ifdef FCEUXK_HAVE_CURL
	return true;
#else
	return false;
#endif
}

bool FK_KNRequestDirectory(bool waitingGames)
{
	std::future<FK_KNDirectory> &request = requests[waitingGames ? 1 : 0];
	if (request.valid())
		return false;
	request = std::async(std::launch::async, Fetch, waitingGames);
	return true;
}

bool FK_KNReadDirectory(bool waitingGames, FK_KNDirectory &out)
{
	std::future<FK_KNDirectory> &request = requests[waitingGames ? 1 : 0];
	if (!request.valid() || request.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
		return false;
	out = request.get();
	return true;
}

std::vector<FK_KNAddress> FK_KNReadAddresses(const std::string &dir)
{
	std::vector<FK_KNAddress> entries;
	std::vector<uint8_t> data;
	if (!FK_ReadFile(FK_PathJoin(dir, "kaillera-servers.conf"), data, 256 * 1024))
		return entries;
	std::istringstream stream(std::string(data.begin(), data.end()));
	std::string line;
	while (std::getline(stream, line) && entries.size() < 1000)
	{
		if (!line.empty() && line[line.size() - 1] == '\r')
			line.erase(line.size() - 1);
		const std::vector<std::string> f = Fields(line, '\t');
		FK_KNAddress a;
		if (f.size() != 4 || (f[0] != "server" && f[0] != "peer") || !ParsePort(f[3], &a.port))
			continue;
		a.peer = f[0] == "peer";
		a.name = f[1];
		a.host = f[2];
		if (a.host.empty() || a.host.size() > 253)
			continue;
		entries.push_back(a);
	}
	return entries;
}

bool FK_KNSaveAddresses(const std::string &dir, const std::vector<FK_KNAddress> &entries)
{
	std::string text;
	for (size_t i = 0; i < entries.size(); i++)
	{
		const FK_KNAddress &a = entries[i];
		if (a.host.empty() || a.port < 1 || a.port > 65535)
			continue;
		text += (a.peer ? "peer\t" : "server\t") + Clean(a.name) + "\t" + Clean(a.host) + "\t" + std::to_string(a.port) + "\n";
	}
	return FK_WriteFileAtomic(FK_PathJoin(dir, "kaillera-servers.conf"), text.data(), text.size());
}
