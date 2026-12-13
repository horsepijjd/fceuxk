// FCEUXK - Kaillera synchronization: the per-frame payload protocol shared by the Win32
// kailleraclient.dll backend and the Qt native n02 client, and its binding to the FCEUXK session.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// The design (lockstep startup sync of names, settings and player 1's save, runtime savestate
// transfer with a per-player veto, hidden chat sentinels) follows the Snes9x++ and VirtuaNES-K
// Kaillera code by the same author; the wire format below is FCEUXK's own.
//
// Wire protocol "FKK2"
// --------------------
// Every kailleraModifyPlayValues() call of the whole game (startup, transfers, frames) sends
// FK_KSYNC_PAYLOAD (5) bytes per player. The size never changes: Kaillera servers combine the
// players' values per frame and do not handle a size that changes during a game, and they
// struggle with big values (the server sends players * connection type * size bytes per packet,
// and resends the last few packets in each datagram). Like Snes9x++ (5 bytes for everything),
// FCEUXK sends very small values very quickly instead: transfers run as back-to-back calls
// without emulating or throttling frames (the backends only pump the UI between calls). 5 bytes =
// 1 control byte (needed to tell idle, begin and data ticks and dropped players apart), 1 pad byte
// on frame ticks, and 4 transfer bytes per data tick (80% of the payload).
//
// Kaillera combines the n-th call of every player into the n-th result ("tick"), delivered to
// everyone in the same order; calls that return 0 (the client is still buffering its frame delay)
// carry no data, but what they sent becomes a later tick. Every peer processes every tick with the
// same rules, so all peers make the same decisions on the same tick; nothing is acknowledged or
// retransmitted, and no padding windows are needed. A tick is an emulated frame if the session was
// in the PLAYING mode before the tick, otherwise a sync tick (no frame).
//
// One player's 5 bytes:
//   [0]      control: 0xD0 idle, 0xD4 begin a blob, 0xD8-0xDB blob data (low 2 bits: the chunk's
//            index in the blob mod 4). 0x00 = no data (player dropped). 0xFC: an FCEUXK build
//            with the older 64-byte "FKK1" protocol. Anything else: not FCEUXK.
//   idle:    [1] NES pad of the sender's local player-1 controller (A B Select Start Up Down Left
//            Right in FCEUX bit order), [2..4] zero
//   begin:   [1] pad (as above), [2] kind (1 hello, 2 savestate), [3..4] zero
//   data:    [1..4] the next 4 bytes of the framed blob: blob size (uint32 LE, 1..the limit of
//            the kind), the blob, its CRC-32 (uint32 LE), zero padding in the last chunk.
//            No pad: data ticks are never frames (a hello is sent during STARTUP, a savestate's
//            chunks follow its begin, which switches every peer to TRANSFER); a data tick that
//            would be a frame is a violation.
// The chunks of a blob follow its begin in order, one per tick. A blob is complete when all
// bytes arrived and the CRC matches. Any violation (unknown control byte, data without a begin
// or with a wrong chunk index, non-zero padding, a size over the limit, a bad CRC, a blob kind
// that is not allowed now) ends the game on every peer with a message. Throughput: 4 bytes per
// tick, 256 ticks per KB.
//// Session
//   STARTUP: every player sends a hello blob: "FKH1", protocol version 2, player number, flags
//     (bit0 allows savestate transfers, bit1 settings present, bit2 battery present), name length,
//     UTF-8 name (nick= from n02.ini, else the netplay nickname), the ROM's SHA-256 (zero if
//     unknown), and for player 1 the settings blob (FK_SettingsCapture: length byte + data) and
//     the battery (FK_SessionCaptureBattery, zlib: uint32 raw size, uint32 packed size, data).
//     Emulation is suppressed. When every present player's hello is complete, all peers: set the
//     player names, compare ROM hashes, agree that savestate transfers are allowed only if every
//     player allows them, apply player 1's settings (others), power-cycle, apply player 1's
//     battery (others, in memory only), start the automatic movie, and enter PLAYING.
//   PLAYING: each tick is a frame; pads of players 1-4 go to the FCEUX ports (Four Score for 3-4).
//   TRANSFER: player 1 loaded a state (only if transfers are allowed): it sends a savestate blob
//     (FK_SessionCaptureState). From the tick after its begin, emulation is suppressed; when the blob
//     is complete every peer (player 1 too) loads it with FK_SessionApplyState, a new automatic
//     movie segment starts, and the session returns to PLAYING.
// Chat
//   Ordinary text goes through kailleraChatSend. Messages starting with "\r\n" are never shown:
//   FCEUXK sends "\r\nFKN<player>" once at game start so peers can map the Kaillera nick of a
//   chat line to a player number ("\r\nDA..." from Snes9x++ is hidden as well). A mapped line is
//   shown with that player's hello name (the name in the movie authors). A peer's own chat lines
//   echoed by the server are not shown twice. Text on the wire is 8-bit: the Win32 backend sends
//   the ANSI code page (what the n02 window shows) and accepts UTF-8 or ANSI.
// Ports: a native client (Qt n02) implements FK_KSyncTransport with its own game-data and chat
//   messages and uses the driver API below exactly like the Win32 backend; the bytes above are
//   then identical, so DLL and native players can share a game.

#ifndef FCEUXK_KAILLERA_SYNC_H
#define FCEUXK_KAILLERA_SYNC_H

#include <stddef.h>
#include <stdint.h>
#include <map>
#include <string>
#include <vector>

#define FK_KSYNC_PAYLOAD 5             // bytes per player in every kailleraModifyPlayValues call
#define FK_KSYNC_IDLE 0xD0             // control bytes of FKK2
#define FK_KSYNC_BEGIN 0xD4
#define FK_KSYNC_DATA 0xD8             // | chunk index mod 4
#define FK_KSYNC_MAGIC_FKK1 0xFC       // the older 64-byte protocol (refused)
#define FK_KSYNC_CHUNK 4               // blob bytes per data tick
#define FK_KSYNC_MAX_SLOTS 8           // Kaillera returns up to 8 players
#define FK_KSYNC_BUFFER (FK_KSYNC_PAYLOAD * FK_KSYNC_MAX_SLOTS)
#define FK_KSYNC_VERSION 2
#define FK_KSYNC_HELLO_LIMIT (2u * 1024u * 1024u)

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
	// Captures the hello (settings and battery for player 1) and sends the chat sentinel.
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

	// A chat line from the Kaillera client (UTF-8). Hidden sentinels are consumed here.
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
		std::vector<uint8_t> bytes;       // framed: size, blob, CRC-32, zero padding
		size_t offset;
		uint32_t chunks;                  // data chunks sent
		bool begun;
	};
	struct Incoming
	{
		bool active;
		uint8_t kind;
		uint32_t total;                   // blob size, 0 until the first chunk arrived
		uint32_t chunks;                  // data chunks received
		std::vector<uint8_t> bytes;       // framed bytes received
		Incoming() : active(false), kind(0), total(0), chunks(0) {}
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
		Hello() : done(false), allowState(false), hasRom(false), hasBattery(false) {}
	};

	void BuildSend(uint8_t *out, uint8_t pad);
	void Queue(uint8_t kind, const std::vector<uint8_t> &blob);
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
	std::string endReason;
	uint64_t ticks;
	uint64_t syncStartTick;           // first tick of the synchronization in progress
	uint64_t syncStartUs;
	size_t syncBytes;
	SyncStats lastSync;
	std::vector<Outgoing> outgoing;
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

#endif
