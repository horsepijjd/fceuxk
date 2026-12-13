// FCEUXK - Kaillera synchronization: the per-frame payload protocol shared by the Win32
// kailleraclient.dll backend and the Qt native n02 client, and its binding to the FCEUXK session.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// The design (lockstep startup sync of names, settings and player 1's save, runtime savestate
// transfer with a per-player veto, chat names) follows the Snes9x++ and VirtuaNES-K
// Kaillera code by the same author; the wire format below is FCEUXK's own.
//
// How Kaillera clients and servers behave (measured, kspeed stream, December 2026)
// --------------------------------------------------------------------------------
// Measured with the real n02 v0.18 kailleraclient.dll (x64 and x86), the native n02 core in
// kaillera/n02 and EmuLinker-K 1.0.2, with 0, 50, 100 and 150 ms of added round trip.
// - kailleraModifyPlayValues has no 60 calls/s limit. Each call sends a value and returns the
//   oldest tick not yet returned; it blocks only while the client already has W values in flight,
//   W = (frame delay + 1) * connection type, where EmuLinker-K's frame delay is
//   floor(ping * 60 / 1000 / connection type) + 1. Called back-to-back (as Snes9x++ and FCEUXK
//   do during transfers) a client makes W calls per round trip: about 60 + 120 * type / RTT(ms)
//   calls/s. Measured: 2200-5000 calls/s on loopback; at +100 ms 78 calls/s with "LAN (60 PPS)"
//   (type 1, W = 8) and 175 calls/s with "Bad" (type 6, W = 18). The server waits for every
//   player's n-th value, so the slowest player's W / RTT limits the game. A frame-paced client
//   makes 60 calls/s, so only the synchronization ticks below gain from back-to-back calls.
// - The game data cache: the server keeps the last 256 combined values it sent to each player;
//   a repeat is sent as a 1-byte index (Kaillera 0.83 message 0x13) instead of the data (0x12).
//   Idle and padding values hit it; transfer data, which changes every tick, misses it and evicts
//   older entries (EmuLinker-K and n02 use the same FIFO order, so the indexes stay in step). The
//   cache saves bandwidth, not round trips: varying and constant values ran at the same call rate
//   at +100 ms, and within 10-25% of each other on loopback. n02 never sends 0x13 itself.
// - n02 v0.18 (the DLL, not the open n02 core) starts every game with a 60-call window: for its
//   first 60 calls it sends the value of call 0 again instead of the value it was given and
//   returns "ticks" that hold its own call-0 value in every player's slot (or 0 while its frame
//   delay is buffering). What the application sends in those calls is lost and the returned ticks
//   differ between players. Snes9x++ clears this window with 60 calls of zero padding before its
//   first transfer (30 + 30 in win32/kaillera.cpp); FKK3 uses the warm-up below instead.
// - EmuLinker-K starts the game with a few ticks of zeros for every player (6 on loopback, 12 at
//   +100 ms); n02 v0.18 hides them inside its 60-call window, the native core returns them.
// - Snes9x++ 0.1d (tests/fceuxk/realdll/run_snes9xpp_speed.ps1, same x64 DLL, EmuLinker-K and
//   relay, two players): it also calls back-to-back during transfers and makes the same number
//   of calls per second as FCEUXK at +50/100/150 ms (95/78/72 calls/s LAN, 226/175/118 Bad), but
//   carries 4 bytes per call (opcode + 4 data bytes) against FCEUXK's 5, so FCEUXK moves about
//   25% more bytes per second. With connection type 6 the server never returns its size value
//   (call 61), so Snes9x++ skips its startup SRAM transfer. Without added latency the calls are
//   limited by the processes themselves: refreshing the window title on every percent made
//   FCEUXK's Win32 transfers take up to twice as long, so it is refreshed every 200 ms.
//
// Wire protocol "FKK3"
// --------------------
// Every kailleraModifyPlayValues() call of the whole game (warm-up, startup, transfers, frames)
// sends FK_KSYNC_PAYLOAD (5) bytes per player. The size never changes: Kaillera servers combine
// the players' values per frame and do not handle a size that changes during a game, and they
// struggle with big values (the server sends players * connection type * size bytes per packet,
// and resends the last few packets in each datagram). Like Snes9x++ (5 bytes for everything),
// FCEUXK sends very small values very quickly instead: transfers run as back-to-back calls
// without emulating or throttling frames (the backends only pump the UI between calls), and data
// ticks carry 5 bytes of the transfer (no control byte: the begin tick gives the length).
//
// Kaillera combines the n-th call of every player into the n-th result ("tick"), delivered to
// everyone in the same order; calls that return 0 (the client is still buffering its frame delay)
// carry no data, but what they sent becomes a later tick. After the warm-up every peer processes
// every tick with the same rules, so all peers make the same decisions on the same tick; nothing
// is acknowledged or retransmitted, and no padding windows are needed. A tick is an emulated frame
// if the session was in the PLAYING mode before the tick, otherwise a sync tick (no frame).
//
// One player's 5 bytes:
//   [0]      control: 0xC8 warm-up, 0xD0 idle, 0xD4 begin a blob. 0x00 = no data (the player
//            dropped, or the server's zero ticks at the start). 0xFC: FCEUXK with the 64-byte
//            protocol FKK1; 0xD8-0xDB, or 0xD4 during the warm-up: FKK2. Anything else: not FCEUXK.
//   warm-up: [1] zero, [2] the sender's player number, [3] 1 once the sender received a real
//            tick (else 0), [4] call counter: 0 in the first call, then 1-255 (never 0 again)
//   idle:    [1] NES pad of the sender's local player-1 controller (A B Select Start Up Down Left
//            Right in FCEUX bit order), [2..4] zero
//   begin:   [1] pad (as above), [2] kind (bits 7-6: 1 hello, 2 savestate) and bits 21-16 of the
//            blob size, [3] bits 15-8, [4] bits 7-0 (size 1..the limit of the kind, < 4 MB)
//   data:    the ceil((size + 4) / 5) ticks after a begin are that player's data ticks, all five
//            bytes: the blob, its CRC-32 (uint32 LE), zero padding in the last tick. Data ticks
//            are never frames (a hello is sent during STARTUP, a savestate's data follows its
//            begin, which switches every peer to TRANSFER).
// A blob is complete when all its data ticks arrived and the CRC matches. Any violation (unknown
// control byte, non-zero padding, a size over the limit, a bad CRC, a blob kind that is not
// allowed now) ends the game on every peer with a message. Throughput: 5 bytes per tick, 205
// ticks per KB.
// Session
//   WARM-UP: every player sends warm-up values. A returned tick is real if every player's slot is
//     zero or a warm-up value with that slot's player number, and the own slot's counter is not 0
//     (n02 v0.18's fake ticks hold the own call-0 value in every slot); others are skipped
//     locally. After the first real tick a player sets its ready byte. The first tick in which
//     player 1 and every other non-zero slot are ready ends the warm-up on every peer (it is the
//     same tick everywhere: it holds values sent after their senders saw real ticks). Players
//     whose slot is zero in that tick are out of the game. A tick in which someone is ready and
//     player 1's slot is zero ends the game ("player 1 left").
//   STARTUP: every player sends a hello blob: "FKH1", protocol version 4, player number, flags
//     (bit0 allows savestate transfers, bit1 settings present, bit2 battery present), name length,
//     UTF-8 name (nick= from n02.ini, else the netplay nickname), the ROM's SHA-256 (zero if
//     unknown), and for player 1 the settings blob (FK_SettingsCapture: length byte + data) and
//     the battery (FK_SessionCaptureBatteryCompact, zlib: uint32 raw size, uint32 packed size,
//     data). FDS games send FKB1 type 3, only the changes against the original disk image (see
//     FK_FdsDeltaEncode below; version 3 sent every side in full). No savestate is sent.
//     Emulation is suppressed. When every present player's hello is complete, all peers: set the
//     player names, compare ROM hashes, agree that savestate transfers are allowed only if every
//     player allows them, apply player 1's settings (others), power-cycle like FCEUX's movie
//     playback (FK_SessionPowerCycle), apply player 1's battery (others, in memory only), start
//     the automatic movie from this power-on, and enter PLAYING.
//     Startup sizes (player 1's hello, tests/fceuxk/kaillera_sync_test.cpp): 62 bytes without a
//     battery, about 1 KB for a typical 8 KB save, 8.1 KB for an incompressible 8 KB save, 64 KB
//     for an incompressible 64 KB MMC5 save; FDS 93 bytes unmodified, about 2.1 KB with a 2 KB
//     saved file (version 3: 41 KB per side with 40 KB of game data). At 390 bytes per second
//     (+100 ms, LAN) that is 0.2 s, 2.6 s, 21 s, 168 s; FDS 0.3 s and 5.6 s (version 3: 106 s per side).
//   PLAYING: each tick is a frame; pads of players 1-4 go to the FCEUX ports (Four Score for 3-4).
//   TRANSFER: player 1 loaded a state (only if transfers are allowed): it sends a savestate blob
//     (FK_SessionCaptureState). From the tick after its begin, emulation is suppressed; when the blob
//     is complete every peer (player 1 too) loads it with FK_SessionApplyState, a new automatic
//     movie segment starts, and the session returns to PLAYING.
// Chat
//   Ordinary text goes through kailleraChatSend; FCEUXK sends nothing else over chat. A line's
//   Kaillera nick is mapped to a player number through the hello names (the hello name is the
//   Kaillera nick: n02.ini nick= for the DLL, the login nick for the native client); a nick two
//   players share, or one no hello has, is shown as it is, without a player number. Lines
//   starting with "\r\n" are data escapes and never shown ("\r\nDA..." from Snes9x++,
//   "\r\nFKN<player>" from earlier FCEUXK builds, which these builds still accept: chat then
//   shows the Kaillera nick). There is no hidden chat line for the DLL: n02 v0.18 shows every
//   game chat line in its room window, "\r\nDA" included (tests/fceuxk/realdll/n02_chat_hide.ps1),
//   so mapping by chat sentinels would put a visible line in every n02 window. A peer's own chat lines
//   echoed by the server are not shown twice. Text on the wire is 8-bit: the Win32 backend sends
//   the ANSI code page (what the n02 window shows) and accepts UTF-8 or ANSI.
// Ports: a native client (Qt n02) implements FK_KSyncTransport with its own game-data and chat
//   messages and uses the driver API below exactly like the Win32 backend; the bytes above are
//   then identical, so DLL and native players can share a game.

#ifndef FCEUXK_KAILLERA_SYNC_H
#define FCEUXK_KAILLERA_SYNC_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>

#define FK_KSYNC_PAYLOAD 5             // bytes per player in every kailleraModifyPlayValues call
#define FK_KSYNC_WARMUP 0xC8           // control bytes of FKK3
#define FK_KSYNC_IDLE 0xD0
#define FK_KSYNC_BEGIN 0xD4
#define FK_KSYNC_MAGIC_FKK1 0xFC       // the older 64-byte protocol (refused)
#define FK_KSYNC_FKK2_DATA 0xD8        // FKK2 data ticks 0xD8-0xDB (refused)
#define FK_KSYNC_CHUNK 5               // blob bytes per data tick
#define FK_KSYNC_MAX_SLOTS 8           // Kaillera returns up to 8 players
#define FK_KSYNC_BUFFER (FK_KSYNC_PAYLOAD * FK_KSYNC_MAX_SLOTS)
#define FK_KSYNC_VERSION 4
#define FK_KSYNC_HELLO_LIMIT (2u * 1024u * 1024u)
#define FK_KSYNC_SIZE_MAX ((1u << 22) - 1)   // largest blob a begin tick can announce
#define FK_KSYNC_WARMUP_TIMEOUT_S 60   // seconds without a finished warm-up before giving up

// What the protocol needs from the Kaillera client. Both functions run on the emulation thread.
struct FK_KSyncTransport
{
	// kailleraModifyPlayValues: values holds `size` bytes to send and has room for
	// FK_KSYNC_BUFFER bytes of results. Returns the number of bytes received (players * size),
	// 0 while the client is still buffering, or -1 when the game is over.
	int (*playValues)(void *values, int size, void *user);
	// kailleraChatSend. text is UTF-8; the backend converts it if its client needs another
	// encoding. Returns a negative value on failure.
	int (*chatSend)(const char *text, void *user);
	void *user;
	FK_KSyncTransport() : playValues(NULL), chatSend(NULL), user(NULL) {}
};

// What the protocol needs from the emulator. kaillera_glue.cpp implements it with the FCEUXK
// session API; the loopback test implements it with fakes.
class FK_KSyncCore
{
public:
	virtual ~FK_KSyncCore() {}
	virtual bool CaptureSettings(std::vector<uint8_t> &out) = 0;
	virtual bool ApplySettings(const uint8_t *data, size_t size) = 0;
	virtual bool CaptureBattery(std::vector<uint8_t> &out) = 0;      // empty: no battery
	virtual bool ApplyBattery(const uint8_t *data, size_t size) = 0;
	virtual bool ApplyState(const uint8_t *data, size_t size) = 0;
	virtual void PowerCycle() = 0;
	virtual bool RomHash(uint8_t sha256[32]) = 0;                    // false if unknown
	virtual void SetPlayerName(int player, const char *name) = 0;
	virtual void ChatReceive(int player, const char *name, const char *message) = 0;
	virtual void ChatSystem(const char *message) = 0;
	// The game is synchronized: after startup (startup = true) or after a savestate transfer.
	virtual void Synchronized(bool startup) = 0;
};

struct FK_KSyncOptions
{
	int localPlayer;          // 1-8, 0 = spectator
	int playerCount;          // 1-4
	bool allowStateTransfer;  // false vetoes savestate transfers for everyone
	bool sendBattery;         // player 1: send the battery save at startup
	std::string nickname;     // UTF-8
	FK_KSyncOptions() : localPlayer(0), playerCount(0), allowStateTransfer(true), sendBattery(true) {}
};

// One Kaillera game. Single-threaded: every call runs on the emulation thread.
class FK_KSync
{
public:
	enum Mode { MODE_IDLE, MODE_STARTUP, MODE_PLAYING, MODE_TRANSFER, MODE_ENDED };
	enum StepResult { STEP_ENDED = -1, STEP_WAIT = 0, STEP_FRAME = 1, STEP_SYNC = 2 };

	FK_KSync();
	// Captures the hello (settings and battery for player 1).
	bool Start(const FK_KSyncTransport &transport, FK_KSyncCore *core, const FK_KSyncOptions &options,
		std::string *error);
	// One kailleraModifyPlayValues call with the local pad. On STEP_FRAME joy[0..3] holds the
	// players' pads for this frame; on STEP_SYNC the tick advanced a synchronization step (no
	// frame); STEP_WAIT: the client is buffering (call again); STEP_ENDED: see EndReason().
	StepResult Step(uint8_t localPad, uint8_t joy[4]);
	// True if the next tick is an emulated frame: run the emulator and call Step from the input
	// exchanger. False: call Step outside emulation.
	bool WantsFrame() const { return mode == MODE_PLAYING; }
	Mode GetMode() const { return mode; }
	bool Active() const { return mode != MODE_IDLE && mode != MODE_ENDED; }

	// Player 1 loaded a state: true if a transfer may start now.
	bool CanSendState() const;
	// Queues player 1's state (FK_SessionCaptureState bytes) for every peer.
	bool SendState(const std::vector<uint8_t> &state);
	bool StateTransfersAllowed() const { return stateAllowed; }

	// A chat line from the Kaillera client (UTF-8). "\r\n" data escapes are dropped here.
	void HandleChat(const char *nick, const char *text);
	// Sends a chat line typed by the local player. False if it could not be sent.
	bool SendChat(const char *text);

	// Ends the game locally (the backend then calls kailleraEndGame).
	void End(const std::string &reason);
	const std::string &EndReason() const { return endReason; }

	// Progress of the current synchronization: bytes done and total over all blobs in flight.
	void Progress(uint64_t *done, uint64_t *total, bool *sending) const;
	int LocalPlayer() const { return options.localPlayer; }
	int PlayerCount() const { return options.playerCount; }
	std::string PlayerName(int player) const;      // after startup ("" if unknown)
	uint64_t Ticks() const { return ticks; }

	// The last completed synchronization (startup or savestate): ticks, wall time and blob bytes.
	struct SyncStats
	{
		bool startup;
		uint64_t ticks;
		double seconds;
		size_t bytes;
		SyncStats() : startup(false), ticks(0), seconds(0), bytes(0) {}
	};
	const SyncStats &LastSync() const { return lastSync; }

private:
	struct Outgoing
	{
		uint8_t kind;
		uint32_t size;                    // blob size (announced in the begin tick)
		std::vector<uint8_t> bytes;       // blob, CRC-32, zero padding to a multiple of 5
		size_t offset;
		bool begun;
	};
	struct Incoming
	{
		bool active;
		uint8_t kind;
		uint32_t total;                   // blob size from the begin tick
		uint32_t left;                    // data ticks still to come
		std::vector<uint8_t> bytes;       // data bytes received
		Incoming() : active(false), kind(0), total(0), left(0) {}
	};
	struct Hello
	{
		bool done;
		bool allowState;
		bool hasRom;
		uint8_t rom[32];
		std::string name;
		std::vector<uint8_t> settings;
		bool hasBattery;
		std::vector<uint8_t> battery;   // still compressed
		Hello() : done(false), allowState(false), hasRom(false), hasBattery(false) { memset(rom, 0, sizeof(rom)); }
	};

	void BuildSend(uint8_t *out, uint8_t pad);
	void Queue(uint8_t kind, const std::vector<uint8_t> &blob);
	StepResult WarmUp(const uint8_t *buf, int slots);
	bool ProcessSlot(int index, const uint8_t *slot, bool frame);
	bool BlobComplete(int index, uint8_t kind, std::vector<uint8_t> &bytes);
	bool ParseHello(int index, const std::vector<uint8_t> &bytes);
	void FinishStartup();
	void Fail(const std::string &reason);
	std::vector<uint8_t> BuildHello();

	FK_KSyncTransport transport;
	FK_KSyncCore *core;
	FK_KSyncOptions options;
	Mode mode;
	bool warm;                        // STARTUP: still in the warm-up
	bool localReady;                  // a real tick arrived (sent in the warm-up values)
	uint8_t warmCounter;              // warm-up call counter: 0, then 1-255
	uint64_t warmStartUs;
	std::string endReason;
	uint64_t ticks;
	uint64_t syncStartTick;           // first tick of the synchronization in progress
	uint64_t syncStartUs;
	size_t syncBytes;
	SyncStats lastSync;
	std::vector<Outgoing> outgoing;
	std::vector<uint8_t> pendingHello;   // queued when the warm-up ends
	Incoming incoming[FK_KSYNC_MAX_SLOTS];
	Hello hellos[FK_KSYNC_MAX_SLOTS];
	bool absent[FK_KSYNC_MAX_SLOTS];
	std::string names[FK_KSYNC_MAX_SLOTS];
	bool stateAllowed;
	bool stateInFlight;               // player 1: a state was queued and not applied yet
	uint8_t localRom[32];
	bool localRomKnown;
	std::map<std::string, int> nickToPlayer;
	std::vector<std::string> sentChat; // own lines not yet echoed back
};

// ---- driver API (kaillera_glue.cpp): one Kaillera game bound to the FCEUXK session ----------
// Usage from a Kaillera gameCallback (emulation thread), after loading the chosen ROM:
//   FK_KailleraBegin(transport, game, &error);
//   while (FK_KailleraActive()) {
//       if (FK_KailleraWantsFrame()) run one frame (FCEUI_Emulate + driver update); the session
//           input exchanger calls the protocol with the local player-1 pad
//       else FK_KailleraSyncStep() and keep the window responsive (no throttle needed)
//       FK_KailleraPoll();
//   }
//   FK_KailleraEnd(); then kailleraEndGame() (the client); show FK_KailleraEndReason().
struct FK_KailleraGame
{
	int localPlayer;          // player number from the client (0 = spectator)
	int playerCount;          // number of players from the client
	std::string serverLabel;  // server name or address for the movie header
	std::string nickname;     // FK_KailleraNickname(exeDir, romDir)
	bool allowStateTransfer;
	bool sendBattery;
	FK_KailleraGame() : localPlayer(0), playerCount(0), allowStateTransfer(true), sendBattery(true) {}
};

// Starts the FCEUXK session (kind Kaillera) and the protocol, installs the input exchanger,
// chat sender, UI filter and state-load hooks. Requires a loaded game. False (with a message in
// *error, nothing started) for unsupported player numbers or counts (FCEUXK has 4 ports).
bool FK_KailleraBegin(const FK_KSyncTransport &transport, const FK_KailleraGame &game, std::string *error);
bool FK_KailleraActive(void);          // the game runs (false once it ended for any reason)
bool FK_KailleraSessionOpen(void);     // between FK_KailleraBegin and FK_KailleraEnd
bool FK_KailleraWantsFrame(void);
// One synchronization tick outside emulation (FK_KSync::StepResult).
int FK_KailleraSyncStep(void);
// Processes queued chat and drop notifications (also done inside every tick).
void FK_KailleraPoll(void);
// Ends the game from the UI (Netplay > Disconnect); the loop above then exits.
void FK_KailleraRequestEnd(const char *reason);
// Ends the FCEUXK session and the protocol. Safe to call twice.
void FK_KailleraEnd(void);
std::string FK_KailleraEndReason(void);
// Status for a title bar: "" when nothing is being synchronized.
std::string FK_KailleraStatusText(void);
// From the Kaillera client, any thread: queued and handled on the emulation thread.
// Text and nicknames must be UTF-8.
void FK_KailleraReceiveChat(const char *nick, const char *text);
void FK_KailleraPlayerDropped(const char *nick, int player);
// Automated tests: a non-zero seed replaces the local pad with a pseudo-random pattern.
void FK_KailleraSetTestInput(uint32_t seed);

// ---- FDS disk delta (FKB1 battery type 3, see FK_SessionCaptureBatteryCompact) ---------------
// Every peer has the same ROM (SHA-256), so it has the same original disk image; player 1 sends
// only where its disks differ from it. Block layout: sides (1-8), CRC-32 of the original image
// (all sides, uint32 LE), then runs until the end of the block: uint32 LE offset, uint32 LE
// length (1 or more), that many bytes of player 1's image. Runs are ascending, separated by at
// least FK_FDS_DELTA_GAP equal bytes, and end inside the image. No runs: the disks are unmodified.
#define FK_FDS_SIDE_SIZE 65500
#define FK_FDS_DELTA_GAP 9
void FK_FdsDeltaEncode(const uint8_t *original, const uint8_t *current, uint8_t sides, std::vector<uint8_t> &out);
// Rebuilds player 1's image (sides * FK_FDS_SIDE_SIZE bytes) on this machine's original image.
// False (out unchanged) for a different side count or original image, or a malformed block.
bool FK_FdsDeltaDecode(const uint8_t *original, uint8_t sides, const uint8_t *delta, size_t size, std::vector<uint8_t> &out);

#endif
