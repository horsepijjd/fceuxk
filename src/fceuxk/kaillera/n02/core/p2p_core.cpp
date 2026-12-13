// FCEUXK - n02 peer-to-peer games over the wire protocol of the n02 v0.18 kailleraclient.dll
// ("n02.p2p" transport), so the Qt client and Windows players with the DLL share P2P games.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// Replaces the n02 v0.5r1 peer-to-peer core, whose packets the v0.18 DLL does not understand
// (and the other way round). Implements the p2p_core.h API that ../../native.cpp uses.
//
// Wire format (measured with the DLL, tests/fceuxk/realdll/udp_relay.ps1 + n02p2p_decode.ps1)
// ---------------------------------------------------------------------------------------
// Datagram: [count u8][serial u32 LE][ack u32 LE][count instructions, oldest first].
//   serial: serial of the last (newest) instruction in the datagram; instructions are numbered
//   0, 1, 2... per direction. ack: last serial received in order from the peer (0xFFFFFFFF:
//   none). count 0xFF: acknowledgement / keep-alive only (serial = sender's newest, no body).
//   Every datagram carries the sender's unacknowledged instructions, so a lost datagram is
//   repaired by the next one; idle peers repeat them every 500 ms and send a keep-alive every 5 s.
// Instruction: [length u8][type | flags << 4][length - 1 bytes].
//   0 LOGN  flags 1 request (guest), 2 reply (host) / confirmation (guest):
//           0x0A, application name, game (empty), nick, "n02", "0.18" (NUL-terminated strings)
//   1 EXIT  the peer leaves
//   2 PING  flags 0 ping, 1 echo (5 rounds when a game loads)
//   3 CHAT  NUL-terminated text
//   4 GAME  flags 2 the host's game name (NUL-terminated); 0 the host is choosing a game, which
//           the guest answers with flags 4
//   6 DATA  one value of kailleraModifyPlayValues (each side's n-th DATA is its frame n)
//   7 READY flags 1 ready, 0 not ready
//   8 LOAD  both players are ready: each side sends it and calls gameCallback
//   9 START after the pings: [frame delay u8][smoothing u8][0]; both sides play with the larger
//           delay (the DLL logs "Local delay", "Received delay", "Final delay")
//   10 DROP flags 1: the game ends
// Host: player 1, guest: player 2; a returned tick is player 1's value then player 2's.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <string>
#include <thread>
#include <vector>

#include "p2p_core.h"
#include "../common/k_socket.h"

namespace
{
using Clock = std::chrono::steady_clock;

enum : int { T_LOGN = 0, T_EXIT = 1, T_PING = 2, T_CHAT = 3, T_GAME = 4, T_DATA = 6, T_READY = 7, T_LOAD = 8,
	T_START = 9, T_DROP = 10 };
const uint32_t kNone = 0xFFFFFFFFu;
const size_t kMaxDatagram = 1200;
const size_t kMaxPerDatagram = 32;
const int kResendMs = 500, kKeepAliveMs = 5000, kPeerTimeoutMs = 30000, kGameWaitMs = 8000, kDataTimeoutMs = 15000;
const int kPingRounds = 5;

struct Instruction
{
	int type, flags;
	std::string body;   // after the type byte
};

struct Pending
{
	uint32_t serial;
	std::string bytes;  // type byte + body
};

struct Core
{
	k_socket *sock = nullptr;
	bool host = false, peerKnown = false, connected = false, joined = false;
	sockaddr_in peer{};
	int port = 0;
	std::string app, game, nick, peerName;
	// reliable stream
	uint32_t nextSerial = 0, lastIn = kNone;
	std::deque<Pending> unacked;
	std::deque<Instruction> inbox;
	Clock::time_point lastSend, lastRecv;
	bool ackDue = false;
	// game
	int status = 0;       // 0 none, 1 connected/idle, 2 loading, 3 playing
	bool userReady = false, peerReady = false, peerLoaded = false, loadSent = false;
	int peerStart = -1, delay = 0, frame = 0, dataLen = 0, ping = -1;
	std::deque<std::string> peerData, userData;
	std::deque<std::pair<bool, std::string> > chats;   // (local, text)
	// count-0 datagrams of the old n02 "ssrv" side channel (directory pings)
	std::vector<char> ssrv;
	sockaddr_in ssrvFrom{};
};
Core P;
bool initialized = false;

int Ms(Clock::time_point since) { return (int)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count(); }
void Put32(std::string &s, uint32_t v) { for (int i = 0; i < 4; i++) s.push_back((char)((v >> (8 * i)) & 0xFF)); }
uint32_t Get32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
bool SameAddr(const sockaddr_in &a, const sockaddr_in &b) { return a.sin_port == b.sin_port && a.sin_addr.s_addr == b.sin_addr.s_addr; }

void SendRaw(const std::string &d)
{
	if (!P.sock || !P.peerKnown)
		return;
	P.sock->set_addr(&P.peer);
	P.sock->send(const_cast<char *>(d.data()), (int)d.size());
	P.lastSend = Clock::now();
	P.ackDue = false;
}

void SendAck(void)
{
	std::string d(1, (char)0xFF);
	Put32(d, P.nextSerial ? P.nextSerial - 1 : kNone);
	Put32(d, P.lastIn);
	SendRaw(d);
}

// The unacknowledged instructions, oldest first, as many as fit.
void SendWindow(void)
{
	if (P.unacked.empty())
	{
		SendAck();
		return;
	}
	size_t n = 0, size = 9;
	while (n < P.unacked.size() && n < kMaxPerDatagram && size + 1 + P.unacked[n].bytes.size() <= kMaxDatagram)
		size += 1 + P.unacked[n++].bytes.size();
	std::string d(1, (char)n);
	Put32(d, P.unacked[n - 1].serial);
	Put32(d, P.lastIn);
	for (size_t i = 0; i < n; i++)
	{
		d.push_back((char)P.unacked[i].bytes.size());
		d += P.unacked[i].bytes;
	}
	SendRaw(d);
}

void Queue(int type, int flags, const std::string &body = std::string(), bool now = true)
{
	Pending p;
	p.serial = P.nextSerial++;
	p.bytes.push_back((char)((type & 15) | (flags << 4)));
	p.bytes += body.substr(0, 254);
	P.unacked.push_back(p);
	if (now)
		SendWindow();
}

std::string Strings(std::initializer_list<std::string> list)
{
	std::string s;
	for (const std::string &x : list)
	{
		s += x;
		s.push_back(0);
	}
	return s;
}

void QueueLogin(int flags)
{
	Queue(T_LOGN, flags, std::string(1, (char)0x0A) + Strings({ P.app, std::string(), P.nick, "n02", "0.18" }));
}

// Splits NUL-terminated strings (the last one may lack its NUL).
std::vector<std::string> Split(const std::string &s, size_t from)
{
	std::vector<std::string> out;
	while (from < s.size())
	{
		size_t end = s.find('\0', from);
		if (end == std::string::npos)
			end = s.size();
		out.push_back(s.substr(from, end - from));
		from = end + 1;
	}
	return out;
}

void Parse(const unsigned char *b, int len)
{
	const unsigned count = b[0];
	const uint32_t serial = Get32(b + 1), ack = Get32(b + 5);
	if (ack != kNone)
	{
		while (!P.unacked.empty() && (int32_t)(P.unacked.front().serial - ack) <= 0)
			P.unacked.pop_front();
	}
	if (count == 0xFF || count == 0)
		return;
	// Instruction serials: serial - count + 1 .. serial.
	uint32_t s = serial - count + 1;
	int o = 9;
	for (unsigned i = 0; i < count; i++, s++)
	{
		if (o >= len)
			return;
		const int l = b[o];
		if (l < 1 || o + 1 + l > len)
			return;
		const uint32_t expect = P.lastIn + 1;   // kNone + 1 == 0
		if (s == expect)
		{
			Instruction in;
			in.type = b[o + 1] & 15;
			in.flags = b[o + 1] >> 4;
			in.body.assign((const char *)b + o + 2, l - 1);
			P.inbox.push_back(in);
			P.lastIn = s;
			P.ackDue = true;
		}
		o += 1 + l;
	}
}

// Reads every waiting datagram (non-blocking socket).
void Receive(void)
{
	if (!P.sock)
		return;
	for (int k = 0; k < 256; k++)
	{
		unsigned char buf[2048];
		int len = sizeof(buf);
		sockaddr_in from{};
		if (!P.sock->check_recv((char *)buf, &len, false, &from))
			break;
		if (len >= 2 && buf[0] == 0 && P.ssrv.empty())
		{
			// count 0: side channel (not part of the peer stream)
			P.ssrv.assign((char *)buf + 1, (char *)buf + len);
			P.ssrvFrom = from;
			continue;
		}
		if (len < 9)
			continue;
		if (P.peerKnown && !SameAddr(from, P.peer))
			continue;
		if (!P.peerKnown)
		{
			// A host takes the first login request: serial 0, a LOGN request instruction.
			if (!P.host || buf[0] < 1 || buf[0] == 0xFF || Get32(buf + 1) != (uint32_t)(buf[0] - 1) ||
				len < 11 || (buf[10] & 15) != T_LOGN || (buf[10] >> 4) != 1)
				continue;
			P.peer = from;
			P.peerKnown = true;
		}
		P.lastRecv = Clock::now();
		Parse(buf, len);
	}
}

void Poll(int waitMs)
{
	k_socket::check_sockets(waitMs / 1000, waitMs % 1000);
	Receive();
}

void ResetPeer(void)
{
	P.peerKnown = P.connected = P.joined = false;
	P.peer = sockaddr_in();
	P.nextSerial = 0;
	P.lastIn = kNone;
	P.unacked.clear();
	P.inbox.clear();
	P.status = P.host ? 1 : 0;
	P.userReady = P.peerReady = P.peerLoaded = P.loadSent = false;
	P.peerName.clear();
	P.ping = -1;
}

void StartGameIfReady(void)
{
	if (P.status != 1 || !P.connected || !P.userReady || !P.peerReady || P.game.empty())
		return;
	if (!P.loadSent)
	{
		Queue(T_LOAD, 0);
		P.loadSent = true;
	}
	P.status = 2;
	p2p_game_callback(&P.game[0], P.host ? 1 : 2, 2);
}

void EndedByPeer(void)
{
	P.status = 1;
	P.userReady = P.peerReady = P.peerLoaded = P.loadSent = false;
	P.peerData.clear();
	P.userData.clear();
	p2p_client_dropped_callback(&P.peerName[0], P.host ? 2 : 1);
	p2p_client_dropped_callback(&P.nick[0], P.host ? 1 : 2);
	p2p_end_game_callback();
}

void PeerLeft(void)
{
	const bool wasHost = P.host;
	ResetPeer();
	p2p_peer_left_callback();
	if (!wasHost)
		P.status = 0;
}

// Handles one instruction outside the data path. Returns false if the game ended.
bool Handle(const Instruction &in)
{
	switch (in.type)
	{
	case T_LOGN:
	{
		const std::vector<std::string> f = Split(in.body, 1);
		const std::string app = f.size() > 0 ? f[0] : std::string(), name = f.size() > 2 ? f[2] : std::string();
		if (P.host && !P.connected && in.flags == 1)
		{
			P.peerName = name.substr(0, 31);
			p2p_peer_info_callback(&P.peerName[0], const_cast<char *>(app.c_str()));
			if (app != P.app)
				p2p_core_debug("Emulator/version difference alert! Game may desync!");
			QueueLogin(2);
		}
		else if (P.host && !P.connected && in.flags == 2)
		{
			P.connected = P.joined = true;
			p2p_peer_joined_callback();
			if (P.connected)
			{
				Queue(T_GAME, 2, Strings({ P.game }));
				if (P.userReady)
					Queue(T_READY, 1);
			}
		}
		else if (!P.host && !P.connected && in.flags == 2)
		{
			P.connected = true;
			P.status = 1;
			P.peerName = name.substr(0, 31);
			QueueLogin(2);
			// The host's game follows in a GAME instruction (n02 v0.18 hosts often choose it after
			// the guest connected); the guest is in the room from then on.
			p2p_peer_info_callback(&P.peerName[0], const_cast<char *>(app.c_str()));
		}
		break;
	}
	case T_GAME:
		if (!P.host && P.connected && in.flags == 2)
		{
			const std::vector<std::string> f = Split(in.body, 0);
			P.game = f.empty() ? std::string() : f[0].substr(0, 127);
			P.peerReady = false;
			p2p_hosted_game_callback(&P.game[0]);
			if (P.connected && !P.joined)
			{
				P.joined = true;
				p2p_peer_joined_callback();
			}
			StartGameIfReady();
		}
		else if (!P.host && P.connected && in.flags == 0)
			Queue(T_GAME, 4);
		break;
	case T_READY:
		P.peerReady = in.flags == 1;
		p2p_core_debug("%s is %s", P.peerName.c_str(), P.peerReady ? "ready" : "not ready");
		StartGameIfReady();
		break;
	case T_LOAD:
		P.peerLoaded = true;
		StartGameIfReady();
		break;
	case T_PING:
		if (in.flags == 0)
			Queue(T_PING, 1);
		break;
	case T_CHAT:
	{
		const std::vector<std::string> f = Split(in.body, 0);
		P.chats.push_back(std::make_pair(false, f.empty() ? std::string() : f[0].substr(0, 250)));
		break;
	}
	case T_START:
		P.peerStart = in.body.empty() ? 0 : (unsigned char)in.body[0];
		break;
	case T_DROP:
		if (P.status >= 2)
		{
			EndedByPeer();
			return false;
		}
		break;
	case T_EXIT:
	{
		const bool inGame = P.status >= 2;
		if (inGame)
			EndedByPeer();
		PeerLeft();
		return !inGame;
	}
	default:
		break;
	}
	return true;
}

void DeliverChats(void)
{
	while (!P.chats.empty())
	{
		std::pair<bool, std::string> c = P.chats.front();
		P.chats.pop_front();
		std::vector<char> text(c.second.begin(), c.second.end());
		text.push_back(0);
		std::string who = c.first ? P.nick : P.peerName;
		p2p_chat_callback(&who[0], &text[0]);
	}
}

void Housekeeping(void)
{
	if (!P.peerKnown)
		return;
	if (!P.unacked.empty() && Ms(P.lastSend) >= kResendMs)
		SendWindow();
	else if (P.ackDue)
		SendWindow();
	else if (Ms(P.lastSend) >= kKeepAliveMs)
		SendAck();
	if (P.connected && Ms(P.lastRecv) >= kPeerTimeoutMs)
	{
		p2p_core_debug("peer timed out");
		if (P.status >= 2)
			EndedByPeer();
		PeerLeft();
	}
}

// Waits (pumping the link) until cond() or timeout; false on timeout or if the peer left.
template <typename F> bool WaitFor(F cond, int timeoutMs)
{
	const Clock::time_point start = Clock::now();
	while (!cond())
	{
		if (!P.connected || Ms(start) >= timeoutMs)
			return false;
		Poll(5);
		while (!P.inbox.empty())
		{
			const Instruction in = P.inbox.front();
			P.inbox.pop_front();
			if (in.type == T_DATA)
				P.peerData.push_back(in.body);
			else if (!Handle(in))
				return false;
		}
		Housekeeping();
	}
	return true;
}

bool LoadGame(void)
{
	P.peerData.clear();
	P.userData.clear();
	P.peerStart = -1;
	P.frame = 0;
	if (!P.loadSent)
	{
		Queue(T_LOAD, 0);
		P.loadSent = true;
	}
	if (!WaitFor([] { return P.peerLoaded; }, kGameWaitMs))
		return false;
	// Pings: each side sends kPingRounds pings, one at a time, and echoes the peer's.
	int total = 0;
	for (int i = 0; i < kPingRounds; i++)
	{
		const Clock::time_point t = Clock::now();
		bool echoed = false;
		Queue(T_PING, 0);
		const Clock::time_point start = Clock::now();
		while (!echoed)
		{
			if (!P.connected || Ms(start) >= kGameWaitMs)
				return false;
			Poll(2);
			while (!P.inbox.empty())
			{
				const Instruction in = P.inbox.front();
				P.inbox.pop_front();
				if (in.type == T_PING && in.flags == 1)
					echoed = true;
				else if (in.type == T_DATA)
					P.peerData.push_back(in.body);
				else if (!Handle(in))
					return false;
			}
			Housekeeping();
		}
		total += Ms(t);
	}
	P.ping = total / kPingRounds;
	p2p_ping_callback(P.ping);
	// Frame delay: about two thirds of the round trip in frames (n02 v0.18 sent 0 on loopback
	// and 5 at about 125 ms), at least 1 so a frame's values travel while the previous one runs.
	const int own = (std::max)(1, (std::min)(60, P.ping * 60 * 2 / 3 / 1000));
	std::string body(3, '\0');
	body[0] = (char)own;
	Queue(T_START, 0, body);
	if (!WaitFor([] { return P.peerStart >= 0; }, kGameWaitMs))
		return false;
	P.delay = (std::max)(own, (std::min)(60, P.peerStart));   // n02 v0.18 "Final delay"
	p2p_core_debug("ping %i ms, frame delay %i", P.ping, P.delay);
	P.status = 3;
	return true;
}
}

// ---- p2p_core.h ------------------------------------------------------------------------------
void p2p_send_ssrv_packet(char *cmd, int len, char *host, int port)
{
	if (!initialized || !P.sock || len < 0 || len > 1000)
		return;
	sockaddr_in keep = P.sock->addr;
	if (P.sock->set_address(host, (u_short)port))
	{
		std::string d(1, '\0');
		d.append(cmd, len);
		P.sock->send(&d[0], (int)d.size());
	}
	P.sock->set_addr(&keep);
}

void p2p_send_ssrv_packet(char *cmd, int len, void *sadr)
{
	if (!initialized || !P.sock || len < 0 || len > 1000)
		return;
	sockaddr_in keep = P.sock->addr;
	P.sock->set_addr((sockaddr_in *)sadr);
	std::string d(1, '\0');
	d.append(cmd, len);
	P.sock->send(&d[0], (int)d.size());
	P.sock->set_addr(&keep);
}

bool p2p_is_connected() { return initialized && P.connected && P.status != 0 && P.sock; }
int p2p_get_frames_count() { return P.frame; }
int p2p_core_get_port() { return P.port; }

bool p2p_core_cleanup()
{
	if (initialized)
	{
		delete P.sock;
		P.sock = nullptr;
		P.chats.clear();
		initialized = false;
	}
	return true;
}

bool p2p_disconnect()
{
	if (!initialized)
		return true;
	if (P.connected && P.status > 1)
	{
		p2p_core_debug("Cant quit while in game");
		return false;
	}
	if (P.peerKnown)
	{
		Queue(T_EXIT, 0);
		SendWindow();
	}
	P.connected = false;
	P.status = 0;
	return true;
}

bool p2p_core_initialize(bool host, int port, char *appname, char *gamename, char *username)
{
	if (initialized)
		p2p_core_cleanup();
	P = Core();
	P.host = host;
	P.app = appname ? appname : "";
	P.game = gamename ? std::string(gamename).substr(0, 127) : std::string();
	P.nick = username ? std::string(username).substr(0, 31) : std::string();
	P.sock = new k_socket;
	if (!P.sock->initialize(port))
	{
		delete P.sock;
		P.sock = nullptr;
		return false;
	}
	P.port = P.sock->get_port();
	P.status = 1;
	P.lastSend = P.lastRecv = Clock::now();
	initialized = true;
	return true;
}

bool p2p_core_connect(char *ip, int port)
{
	if (!initialized || P.host || !P.sock->set_address(ip, (u_short)port))
		return false;
	P.peer = P.sock->addr;
	P.peerKnown = true;
	P.lastRecv = Clock::now();
	QueueLogin(1);
	return true;
}

void p2p_print_core_status()
{
	p2p_core_debug("P2P{host %d, port %d, connected %d, status %d, ready %d/%d, ping %d, delay %d, frame %d, unacked %d}",
		P.host, P.port, P.connected, P.status, P.userReady, P.peerReady, P.ping, P.delay, P.frame, (int)P.unacked.size());
}

void p2p_retransmit()
{
	if (initialized)
		SendWindow();
}

void p2p_drop_game()
{
	if (!initialized || !P.sock)
		return;
	if (P.peerKnown)
		Queue(T_DROP, 1);
	P.status = P.connected ? 1 : 0;
	P.userReady = P.peerReady = P.peerLoaded = P.loadSent = false;
	P.peerData.clear();
	P.userData.clear();
	p2p_client_dropped_callback(&P.peerName[0], P.host ? 2 : 1);
	p2p_client_dropped_callback(&P.nick[0], P.host ? 1 : 2);
	p2p_end_game_callback();
}

void p2p_set_ready(bool ready)
{
	if (!initialized || P.userReady == ready)
		return;
	P.userReady = ready;
	if (P.connected)
		Queue(T_READY, ready ? 1 : 0);
	p2p_core_debug("You are marked as %s", ready ? "ready" : "not ready");
	StartGameIfReady();
}

void p2p_ping() {}

void p2p_send_chat(const char *text)
{
	if (!initialized || !text)
		return;
	const std::string t = std::string(text).substr(0, 250);
	if (P.peerKnown && P.connected)
		Queue(T_CHAT, 0, Strings({ t }));
	P.chats.push_back(std::make_pair(true, t));   // the sender sees its own line too
	if (P.status < 3)
		DeliverChats();
}

void p2p_step()
{
	if (!initialized)
		return;
	Poll(0);
	while (!P.inbox.empty() && P.status < 2)
	{
		const Instruction in = P.inbox.front();
		P.inbox.pop_front();
		if (in.type != T_DATA)
			Handle(in);
	}
	if (initialized && !P.ssrv.empty())
	{
		std::vector<char> d;
		d.swap(P.ssrv);
		sockaddr_in from = P.ssrvFrom;
		p2p_ssrv_packet_recv_callback(&d[0], (int)d.size(), &from);
	}
	if (initialized)
	{
		Housekeeping();
		DeliverChats();
	}
}

int p2p_modify_play_values(void *values, int size)
{
	if (!p2p_is_connected() || size < 1 || size > 32)
		return -1;
	if (P.status < 3)
	{
		P.dataLen = size;
		if (!LoadGame())
		{
			if (P.connected)
				p2p_drop_game();
			return -1;
		}
	}
	const std::string mine((const char *)values, size);
	P.userData.push_back(mine);
	Queue(T_DATA, 0, mine);
	if (P.frame++ < P.delay)
	{
		DeliverChats();
		return 0;
	}
	const Clock::time_point start = Clock::now();
	Clock::time_point lastResend = start;
	while (P.peerData.empty())
	{
		if (P.status != 3 || !P.connected)
			return -1;
		Poll(5);
		while (!P.inbox.empty() && P.status == 3)
		{
			const Instruction in = P.inbox.front();
			P.inbox.pop_front();
			if (in.type == T_DATA)
				P.peerData.push_back(in.body);
			else if (!Handle(in))
				return -1;
		}
		if (Ms(lastResend) >= 20)
		{
			SendWindow();
			lastResend = Clock::now();
		}
		if (Ms(start) >= kDataTimeoutMs)
		{
			p2p_core_debug("Data timeout. Dropping game");
			p2p_drop_game();
			return -1;
		}
	}
	if (P.ackDue)
		SendWindow();
	std::string peer = P.peerData.front();
	P.peerData.pop_front();
	if (peer.size() != (size_t)size)
	{
		// Both players must send values of one size (like a Kaillera server requires).
		p2p_core_debug("Peer value size %d differs from ours (%d). Dropping game", (int)peer.size(), size);
		p2p_drop_game();
		return -1;
	}
	const std::string own = P.userData.front();
	P.userData.pop_front();
	char *out = (char *)values;
	const std::string &first = P.host ? own : peer, &second = P.host ? peer : own;
	memcpy(out, first.data(), size);
	memcpy(out + size, second.data(), size);
	DeliverChats();
	return size * 2;
}
