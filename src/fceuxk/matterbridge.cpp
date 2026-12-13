// FCEUXK - Matterbridge API client.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Ported from Snes9x++ matterbridge.cpp by the same author. FCEUXK chat text is UTF-8 on every
// platform, so the Windows code page conversions of the original are gone.

#include "matterbridge.h"
#include "chat.h"
#include "session.h"
#include "version.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#if defined(_WIN32)
#define FK_MB_HTTP 1
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#elif defined(FCEUXK_HAVE_CURL)
#define FK_MB_HTTP 1
#include <curl/curl.h>
#endif

namespace
{
typedef std::chrono::steady_clock Clock;
const size_t max_response = 1024 * 1024;
const size_t max_queue = 64;

std::string bounded_chat(std::string text, size_t limit)
{
	for (size_t i = 0; i < text.size(); i++)
	{
		if (static_cast<unsigned char>(text[i]) < 0x20 || text[i] == 0x7f)
			text[i] = ' ';
	}
	if (text.size() > limit)
	{
		while (limit && (static_cast<unsigned char>(text[limit]) & 0xc0) == 0x80)
			--limit;
		text.resize(limit);
	}
	return text;
}

std::string json_string(const std::string &text)
{
	static const char hex[] = "0123456789abcdef";
	std::string result = "\"";
	for (size_t i = 0; i < text.size(); i++)
	{
		const unsigned char c = static_cast<unsigned char>(text[i]);
		if (c == '\\' || c == '"')
			result += '\\';
		if (c < 0x20)
		{
			result += "\\u00";
			result += hex[c >> 4];
			result += hex[c & 15];
		}
		else
			result += static_cast<char>(c);
	}
	return result + '"';
}
void append_utf8(std::string &result, unsigned codepoint)
{
	if (codepoint < 0x80)
		result += static_cast<char>(codepoint);
	else
	{
		if (codepoint < 0x800)
			result += static_cast<char>(0xc0 | (codepoint >> 6));
		else
		{
			if (codepoint < 0x10000)
				result += static_cast<char>(0xe0 | (codepoint >> 12));
			else
			{
				result += static_cast<char>(0xf0 | (codepoint >> 18));
				result += static_cast<char>(0x80 | ((codepoint >> 12) & 63));
			}
			result += static_cast<char>(0x80 | ((codepoint >> 6) & 63));
		}
		result += static_cast<char>(0x80 | (codepoint & 63));
	}
}

struct ApiMessage
{
	std::string text, username, gateway, event, protocol, account;
};

// Reads the string fields of Matterbridge's message objects and skips other JSON values.
class MessageReader
{
public:
	explicit MessageReader(const std::string &body) : cursor(body.c_str()), end(cursor + body.size()) {}

	bool read(const std::string &gateway, std::deque<std::string> &lines)
	{
		if (take('['))
		{
			if (!take(']'))
			{
				do
				{
					ApiMessage msg;
					if (!object(0, &msg))
						return false;
					if (msg.gateway != gateway || msg.protocol == "api" ||
						msg.account.compare(0, 4, "api.") == 0 ||
						(!msg.event.empty() && msg.event != "user_action"))
						continue;
					std::string name = bounded_chat(msg.username, FK_NAME_MAX);
					std::string line = FK_MATTERBRIDGE_PREFIX + (name.empty() ? std::string("Remote") : name) + ": ";
					std::string text = bounded_chat(msg.text, FK_CHAT_MAX);
					if (lines.size() < max_queue && text.find_first_not_of(' ') != std::string::npos)
						lines.push_back(line + text);
				} while (take(','));
				if (!take(']'))
					return false;
			}
		}
		else if (!literal("null")) // an empty Matterbridge ring may serialize as null
			return false;
		peek();
		return cursor == end;
	}

private:
	const char *cursor;
	const char *end;

	char peek()
	{
		while (cursor < end && strchr(" \t\r\n", *cursor) && *cursor)
			++cursor;
		return cursor < end ? *cursor : 0;
	}

	bool take(char c)
	{
		if (peek() != c)
			return false;
		++cursor;
		return true;
	}

	bool literal(const char *word)
	{
		peek();
		const size_t size = strlen(word);
		if ((size_t)(end - cursor) < size || strncmp(cursor, word, size))
			return false;
		cursor += size;
		return true;
	}

	bool hex4(unsigned &value)
	{
		value = 0;
		for (int i = 0; i < 4; ++i)
		{
			const char c = cursor < end ? *cursor : 0;
			if (c >= '0' && c <= '9')
				value = 16 * value + c - '0';
			else if (c >= 'a' && c <= 'f')
				value = 16 * value + c - 'a' + 10;
			else if (c >= 'A' && c <= 'F')
				value = 16 * value + c - 'A' + 10;
			else
				return false;
			++cursor;
		}
		return true;
	}
	bool string(std::string &result)
	{
		if (!take('"'))
			return false;
		while (cursor < end && static_cast<unsigned char>(*cursor) >= 0x20)
		{
			const char c = *cursor++;
			if (c == '"')
				return true;
			if (c != '\\')
			{
				result += c;
				continue;
			}
			if (cursor >= end)
				return false;
			switch (*cursor++)
			{
			case '"': result += '"'; break;
			case '/': result += '/'; break;
			case '\\': result += '\\'; break;
			case 'b': result += '\b'; break;
			case 'f': result += '\f'; break;
			case 'n': result += '\n'; break;
			case 'r': result += '\r'; break;
			case 't': result += '\t'; break;
			case 'u':
			{
				unsigned codepoint;
				if (!hex4(codepoint))
					return false;
				if (codepoint >= 0xd800 && codepoint <= 0xdbff)
				{
					unsigned low;
					if (end - cursor < 2 || cursor[0] != '\\' || cursor[1] != 'u')
						return false;
					cursor += 2;
					if (!hex4(low) || low < 0xdc00 || low > 0xdfff)
						return false;
					codepoint = 0x10000 + ((codepoint - 0xd800) << 10) + low - 0xdc00;
				}
				else if (codepoint >= 0xdc00 && codepoint <= 0xdfff)
					return false;
				append_utf8(result, codepoint);
				break;
			}
			default:
				return false;
			}
		}
		return false;
	}

	bool object(int depth, ApiMessage *message = NULL)
	{
		if (depth > 32 || !take('{'))
			return false;
		if (take('}'))
			return true;
		do
		{
			std::string key;
			if (!string(key) || !take(':'))
				return false;
			std::string *field = NULL;
			if (message)
			{
				if (key == "text") field = &message->text;
				else if (key == "username") field = &message->username;
				else if (key == "gateway") field = &message->gateway;
				else if (key == "event") field = &message->event;
				else if (key == "protocol") field = &message->protocol;
				else if (key == "account") field = &message->account;
			}
			if (field && peek() == '"')
			{
				field->clear();
				if (!string(*field))
					return false;
			}
			else if (!skip(depth + 1))
				return false;
		} while (take(','));
		return take('}');
	}

	bool skip(int depth)
	{
		if (depth > 32)
			return false;
		switch (peek())
		{
		case '{': return object(depth);
		case '[':
			++cursor;
			if (take(']'))
				return true;
			do
			{
				if (!skip(depth + 1))
					return false;
			} while (take(','));
			return take(']');
		case '"':
		{
			std::string unused;
			return string(unused);
		}
		case 'n': return literal("null");
		case 't': return literal("true");
		case 'f': return literal("false");
		default: return number();
		}
	}

	bool digits()
	{
		const char *start = cursor;
		while (cursor < end && *cursor >= '0' && *cursor <= '9')
			++cursor;
		return cursor != start;
	}

	bool number()
	{
		if (cursor < end && *cursor == '-')
			++cursor;
		if (cursor < end && *cursor == '0')
			++cursor;
		else if (!digits())
			return false;
		if (cursor < end && *cursor == '.')
		{
			++cursor;
			if (!digits())
				return false;
		}
		if (cursor < end && (*cursor == 'e' || *cursor == 'E'))
		{
			++cursor;
			if (cursor < end && (*cursor == '+' || *cursor == '-'))
				++cursor;
			return digits();
		}
		return true;
	}
};
#if defined(_WIN32)
std::wstring to_wide(const std::string &text)
{
	const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), NULL, 0);
	std::wstring result(length > 0 ? length : 0, L'\0');
	if (length > 0)
		MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), &result[0], length);
	return result;
}

struct HttpHandle
{
	HINTERNET handle;
	explicit HttpHandle(HINTERNET h) : handle(h) {}
	~HttpHandle() { if (handle) WinHttpCloseHandle(handle); }
	operator HINTERNET() const { return handle; }
};

std::string http_request(const FK_MatterbridgeConfig &config, const char *path,
	const std::string *post, std::string &response)
{
	std::wstring url = to_wide(config.url + path);
	URL_COMPONENTS parts;
	memset(&parts, 0, sizeof(parts));
	parts.dwStructSize = sizeof(parts);
	parts.dwHostNameLength = parts.dwUrlPathLength = static_cast<DWORD>(-1);
	if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts))
		return "Invalid Matterbridge API URL.";

	HttpHandle session(WinHttpOpen(L"" FCEUXK_KAILLERA_APP_NAME, WINHTTP_ACCESS_TYPE_NO_PROXY,
		WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
	if (!session || !WinHttpSetTimeouts(session, 2000, 2000, 2000, post ? 6000 : 2000))
		return "Could not initialize Matterbridge HTTP.";
	const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
	HttpHandle server(WinHttpConnect(session, host.c_str(), parts.nPort, 0));
	if (!server)
		return "Could not connect to the Matterbridge API.";
	const std::wstring route(parts.lpszUrlPath, parts.dwUrlPathLength);
	HttpHandle request(WinHttpOpenRequest(server, post ? L"POST" : L"GET", route.c_str(), NULL,
		WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
		parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0));
	DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_COOKIES;
	if (!request || !WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)))
		return "Could not initialize the Matterbridge request.";

	std::wstring headers = post ? L"Content-Type: application/json\r\n" : L"";
	if (!config.token.empty())
		headers += L"Authorization: Bearer " + to_wide(config.token) + L"\r\n";
	const DWORD post_size = post ? static_cast<DWORD>(post->size()) : 0;
	if (!WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(headers.size()),
			post ? const_cast<char *>(post->data()) : NULL, post_size, post_size, 0) ||
		!WinHttpReceiveResponse(request, NULL))
	{
		char error[96];
		snprintf(error, sizeof(error), "Matterbridge API request failed. Windows error %lu.", GetLastError());
		return error;
	}

	DWORD status = 0, size = sizeof(status);
	if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
			WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
		return "Could not read the Matterbridge HTTP response.";
	if (status < 200 || status >= 300)
	{
		char error[64];
		snprintf(error, sizeof(error), "Matterbridge API returned HTTP %lu.", status);
		return error;
	}
	if (!post)
	{
		const Clock::time_point deadline = Clock::now() + std::chrono::seconds(3);
		char buffer[4096];
		DWORD count;
		do
		{
			if (!WinHttpReadData(request, buffer, sizeof(buffer), &count) ||
				count > max_response - response.size() || Clock::now() > deadline)
				return "Could not read the Matterbridge message buffer.";
			response.append(buffer, count);
		} while (count);
	}
	return std::string();
}
#elif defined(FCEUXK_HAVE_CURL)
size_t receive_http(char *data, size_t size, size_t count, void *context)
{
	std::string &response = *static_cast<std::string *>(context);
	const size_t bytes = size * count;
	if (bytes > max_response - response.size())
		return 0;
	response.append(data, bytes);
	return bytes;
}

std::string http_request(const FK_MatterbridgeConfig &config, const char *path,
	const std::string *post, std::string &response)
{
	static const CURLcode initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
	CURL *request = initialized == CURLE_OK ? curl_easy_init() : NULL;
	if (!request)
		return "Could not initialize Matterbridge HTTP.";

	curl_slist *headers = NULL;
	if (!config.token.empty())
		headers = curl_slist_append(NULL, ("Authorization: Bearer " + config.token).c_str());
	bool headers_ok = config.token.empty() || headers;
	if (post)
	{
		curl_slist *json_headers = curl_slist_append(headers, "Content-Type: application/json");
		if (json_headers)
			headers = json_headers;
		headers_ok = headers_ok && json_headers;
		curl_easy_setopt(request, CURLOPT_POSTFIELDS, post->c_str());
		curl_easy_setopt(request, CURLOPT_POSTFIELDSIZE, static_cast<long>(post->size()));
	}
	const std::string url = config.url + path;
	curl_easy_setopt(request, CURLOPT_URL, url.c_str());
	curl_easy_setopt(request, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(request, CURLOPT_USERAGENT, FCEUXK_KAILLERA_APP_NAME);
	curl_easy_setopt(request, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(request, CURLOPT_FOLLOWLOCATION, 0L);
	curl_easy_setopt(request, CURLOPT_CONNECTTIMEOUT_MS, 2000L);
	curl_easy_setopt(request, CURLOPT_TIMEOUT_MS, post ? 6000L : 3000L);
	curl_easy_setopt(request, CURLOPT_WRITEFUNCTION, receive_http);
	curl_easy_setopt(request, CURLOPT_WRITEDATA, &response);
	const CURLcode result = headers_ok ? curl_easy_perform(request) : CURLE_OUT_OF_MEMORY;
	long status = 0;
	curl_easy_getinfo(request, CURLINFO_RESPONSE_CODE, &status);
	curl_easy_cleanup(request);
	curl_slist_free_all(headers);
	if (result != CURLE_OK)
		return std::string("Matterbridge API request failed. ") + curl_easy_strerror(result);
	if (status < 200 || status >= 300)
	{
		char error[64];
		snprintf(error, sizeof(error), "Matterbridge API returned HTTP %ld.", status);
		return error;
	}
	return std::string();
}
#endif
#ifdef FK_MB_HTTP
struct Bridge
{
	std::mutex mutex;
	std::condition_variable wake;
	FK_MatterbridgeMode mode;
	FK_MatterbridgeConfig config;
	unsigned generation;
	bool closing;
	std::thread worker;
	std::deque<std::pair<std::string, std::string> > outgoing;
	std::deque<std::string> incoming;
	std::string status;
	std::string send_error;

	Bridge() : mode(FK_MATTERBRIDGE_OFF), generation(0), closing(false), status("Disabled.") {}
	~Bridge() { Close(); }

	void Close()
	{
		{
			std::lock_guard<std::mutex> lock(mutex);
			closing = true;
			wake.notify_one();
		}
		if (worker.joinable())
			worker.join();
	}

	void reset(FK_MatterbridgeMode next)
	{
		mode = next;
		++generation;
		outgoing.clear();
		incoming.clear();
		send_error.clear();
		status = mode == FK_MATTERBRIDGE_OFF ? "Disabled." : "Connecting to Matterbridge...";
		wake.notify_one();
	}

	void run()
	{
		std::unique_lock<std::mutex> lock(mutex);
		while (!closing)
		{
			while (!closing && mode == FK_MATTERBRIDGE_OFF)
				wake.wait(lock);
			if (closing)
				break;
			const FK_MatterbridgeConfig active_config = config;
			const unsigned active_generation = generation;
			Clock::time_point next_poll = Clock::now();
			bool initial_poll = true;
			while (!closing && active_generation == generation)
			{
				if (Clock::now() >= next_poll)
				{
					lock.unlock();
					std::string body;
					std::string error = http_request(active_config, "/api/messages", NULL, body);
					std::deque<std::string> lines;
					if (error.empty() && !MessageReader(body).read(active_config.gateway, lines))
						error = "Matterbridge returned an invalid message buffer.";
					lock.lock();
					if (closing || active_generation != generation)
						break;
					if (error.empty())
					{
						// The API buffer may still hold messages from before we connected.
						if (!initial_poll)
						{
							for (size_t i = 0; i < lines.size() && incoming.size() < max_queue; i++)
								incoming.push_back(lines[i]);
						}
						initial_poll = false;
						status = "Connected to Matterbridge.";
					}
					else
						status = error;
					next_poll = Clock::now() + std::chrono::seconds(1);
				}
				else if (!outgoing.empty())
				{
					std::pair<std::string, std::string> message = outgoing.front();
					outgoing.pop_front();
					lock.unlock();
					const std::string payload = "{\"username\":" + json_string(message.first) +
						",\"text\":" + json_string(message.second) +
						",\"gateway\":" + json_string(active_config.gateway) + "}";
					std::string response;
					std::string error = http_request(active_config, "/api/message", &payload, response);
					lock.lock();
					if (active_generation == generation)
						send_error = error.empty() ? "" : "Could not confirm chat delivery. " + error;
				}
				else
					wake.wait_until(lock, next_poll);
			}
		}
	}
};

Bridge &TheBridge()
{
	static Bridge bridge;
	return bridge;
}
#endif

std::mutex settingsMutex;
FK_MatterbridgeConfig userConfig;
bool userEnabled = false;
}
bool FK_MatterbridgeSupported(void)
{
#ifdef FK_MB_HTTP
	return true;
#else
	return false;
#endif
}

bool FK_MatterbridgeValidConfig(const FK_MatterbridgeConfig &config)
{
	const std::string &url = config.url;
	const size_t separator = url.find("://");
	if ((url.compare(0, 7, "http://") != 0 && url.compare(0, 8, "https://") != 0) ||
		url.size() <= separator + 3 || url[separator + 3] == '/' ||
		url.find_first_of(" ?#@\\\t\r\n") != std::string::npos ||
		config.gateway.find_first_not_of(" \t\r\n") == std::string::npos ||
		config.gateway.find_first_of("\r\n") != std::string::npos)
		return false;
	for (size_t i = 0; i < config.token.size(); i++)
	{
		const unsigned char c = static_cast<unsigned char>(config.token[i]);
		if (c <= ' ' || c >= 0x7f)
			return false;
	}
	return true;
}

bool FK_MatterbridgeSetup(const FK_MatterbridgeConfig &config, bool enabled)
{
	if (enabled && (!FK_MatterbridgeSupported() || !FK_MatterbridgeValidConfig(config)))
		return false;
	FK_MatterbridgeConfig normalized = config;
	while (!normalized.url.empty() && normalized.url[normalized.url.size() - 1] == '/')
		normalized.url.erase(normalized.url.size() - 1);
	{
		std::lock_guard<std::mutex> lock(settingsMutex);
		userConfig = normalized;
		userEnabled = enabled;
	}
	FK_MatterbridgeUpdate();
	return true;
}

FK_MatterbridgeConfig FK_MatterbridgeGetConfig(void)
{
	std::lock_guard<std::mutex> lock(settingsMutex);
	return userConfig;
}

bool FK_MatterbridgeIsEnabledByUser(void)
{
	std::lock_guard<std::mutex> lock(settingsMutex);
	return userEnabled;
}

FK_MatterbridgeMode FK_MatterbridgeCurrentMode(void)
{
	switch (FK_SessionGetKind())
	{
	case FK_SESSION_NONE: return FK_MATTERBRIDGE_OFFLINE;
	case FK_SESSION_NATIVE: return FK_SessionIsHost() ? FK_MATTERBRIDGE_HOST : FK_MATTERBRIDGE_OFF;
	default: return FK_MATTERBRIDGE_OFF;   // Kaillera servers have their own chat
	}
}

void FK_MatterbridgeUpdate(void)
{
#ifdef FK_MB_HTTP
	FK_MatterbridgeConfig config;
	bool enabled;
	{
		std::lock_guard<std::mutex> lock(settingsMutex);
		config = userConfig;
		enabled = userEnabled;
	}
	const FK_MatterbridgeMode desired = enabled ? FK_MatterbridgeCurrentMode() : FK_MATTERBRIDGE_OFF;
	Bridge &bridge = TheBridge();
	std::lock_guard<std::mutex> lock(bridge.mutex);
	if (bridge.closing)
		return;
	if (bridge.mode == desired && (desired == FK_MATTERBRIDGE_OFF ||
		(bridge.config.url == config.url && bridge.config.gateway == config.gateway && bridge.config.token == config.token)))
		return;
	if (desired != FK_MATTERBRIDGE_OFF && !bridge.worker.joinable())
	{
		try
		{
			bridge.worker = std::thread(&Bridge::run, &bridge);
		}
		catch (const std::system_error &)
		{
			bridge.status = "Could not start the Matterbridge thread.";
			return;
		}
	}
	bridge.config = desired == FK_MATTERBRIDGE_OFF ? FK_MatterbridgeConfig() : config;
	bridge.reset(desired);
#endif
}

void FK_MatterbridgeShutdown(void)
{
#ifdef FK_MB_HTTP
	TheBridge().Close();
#endif
}

bool FK_MatterbridgeEnabled(FK_MatterbridgeMode mode)
{
#ifdef FK_MB_HTTP
	Bridge &bridge = TheBridge();
	std::lock_guard<std::mutex> lock(bridge.mutex);
	return mode != FK_MATTERBRIDGE_OFF && bridge.mode == mode && !bridge.closing;
#else
	(void)mode;
	return false;
#endif
}

std::string FK_MatterbridgeStatus(void)
{
#ifdef FK_MB_HTTP
	Bridge &bridge = TheBridge();
	std::lock_guard<std::mutex> lock(bridge.mutex);
	if (bridge.mode == FK_MATTERBRIDGE_OFF && FK_MatterbridgeIsEnabledByUser())
		return "Enabled; not used in this kind of game (Kaillera or netplay guest).";
	return bridge.send_error.empty() ? bridge.status : bridge.status + " " + bridge.send_error;
#else
	return "Matterbridge support was not compiled in (libcurl was not found).";
#endif
}

void FK_MatterbridgeSend(FK_MatterbridgeMode mode, const char *name, const char *text)
{
#ifdef FK_MB_HTTP
	if (!text || !*text)
		return;
	Bridge &bridge = TheBridge();
	std::lock_guard<std::mutex> lock(bridge.mutex);
	if (mode != FK_MATTERBRIDGE_OFF && bridge.mode == mode && bridge.outgoing.size() < max_queue)
	{
		bridge.outgoing.push_back(std::make_pair(std::string(name && *name ? name : "Player"),
			bounded_chat(text, FK_CHAT_MAX)));
		bridge.wake.notify_one();
	}
#else
	(void)mode; (void)name; (void)text;
#endif
}

bool FK_MatterbridgeReceive(FK_MatterbridgeMode mode, std::string &line)
{
#ifdef FK_MB_HTTP
	Bridge &bridge = TheBridge();
	std::lock_guard<std::mutex> lock(bridge.mutex);
	if (mode == FK_MATTERBRIDGE_OFF || bridge.mode != mode || bridge.incoming.empty())
		return false;
	line = bridge.incoming.front();
	bridge.incoming.pop_front();
	return true;
#else
	(void)mode; (void)line;
	return false;
#endif
}
