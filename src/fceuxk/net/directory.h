// FCEUXK native netplay: ZBattle II waiting-game directory client (internal).
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Ported from VirtuaNES-K's KNet.cpp (Register, KListGames) by the same author.
//
// Protocol (ZBattle II src/virtuanes.rs): one text line per command over TCP 7846 or TLS 7847.
// HOST4/HOSTUDP (plain) and HOST6/HOST7 (TLS) publish a game, the directory answers VERIFY and
// checks the game port with VNPROBE/VNPROOF over the game's transport, then OK. PING and
// COUNT keep the listing alive. LIST7/LISTUDP (with older fallbacks) list waiting games.

#ifndef FCEUXK_NET_DIRECTORY_H
#define FCEUXK_NET_DIRECTORY_H

#include "net.h"
#include "socket.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace fceuxk {
namespace net {

class UdpEndpoint;

namespace dir {

// Blocking helpers that pump a link until a condition holds. cancel may be null.
bool WaitReady(Link& link, unsigned timeoutMs, const std::atomic<bool>* cancel);
bool WriteAll(Link& link, const std::string& text, unsigned timeoutMs, const std::atomic<bool>* cancel);
// Reads one '\n'-terminated line (without the terminator).
bool ReadLine(Link& link, std::string& line, unsigned timeoutMs, const std::atomic<bool>* cancel, size_t limit = 1536);

// Connects to a directory ("host" or "host:port"). With tls, verifies the certificate chain against
// the system roots (plus trustPem) and the name.
std::unique_ptr<Link> Connect(const std::string& address, bool tls, const std::string& trustPem,
                              std::string& error, const std::atomic<bool>* cancel);

class Listing {
public:
	struct Params {
		Params() : tls(false), port(0), maxPlayers(2), level(Encryption::None), force(false), udp(false), udpEndpoint(NULL) {}
		std::string directory, trustPem;
		bool tls;
		uint16_t port;
		int maxPlayers;
		std::string title, nick;
		Encryption level;
		bool force;
		std::string fingerprint;
		bool udp;
		UdpEndpoint* udpEndpoint; // answers UDP probes; must outlive Stop()
	};
	Listing();
	~Listing();
	// Starts publishing on a worker thread. changed is called (on that thread) when Status changes.
	void Start(const Params& params, const std::function<void()>& changed);
	void Stop();
	void SetPlayers(int players) { players_ = players; }
	std::string Status() const;
	bool Running() const { return thread_.joinable(); }
	// The reply to a TCP "VNPROBE\n" on the game port while a check is pending, else empty.
	std::string TcpProof() const;

private:
	void Run();
	void SetStatus(const std::string& status);
	Params params_;
	std::function<void()> changed_;
	std::thread thread_;
	std::atomic<bool> cancel_;
	std::atomic<int> players_;
	mutable std::mutex lock_;
	std::string status_, tcpProof_;
	Listing(const Listing&);
	Listing& operator=(const Listing&);
};

} // namespace dir
} // namespace net
} // namespace fceuxk

#endif
