// FCEUXK native netplay: public API.
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Design ported from VirtuaNES-K's KNet by the same author.
//
// See README.md in this directory for the wire protocol and a usage walkthrough.
// All strings are UTF-8. No call blocks except Session::Close and Session::WaitConfirmed.

#ifndef FCEUXK_NET_NET_H
#define FCEUXK_NET_NET_H

#include <stddef.h>
#include <stdint.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fceuxk {
namespace net {

typedef std::vector<uint8_t> Bytes;

enum {
	kMaxPlayers = 4,
	kSpectatorSlot = 4,       // selfSlot of a spectator
	kMaxDelay = 20,           // frames
	kMaxSpectators = 8,
	kDefaultRollbackFrames = 8,
	kMaxRollbackFrames = 16,
	kDefaultPort = 4046,
	kRomLimit = 8 * 1024 * 1024,
	kStateLimit = 4 * 1024 * 1024,
	kSaveLimit = 1024 * 1024,
	kSettingsLimit = 64 * 1024,
	kChatLimit = 160,         // bytes per message
	kNickLimit = 32           // bytes per nickname
};

enum class Transport : uint8_t { Tcp = 0, Udp = 1 };

// None: plaintext. Data: lobby, transfers and chat over TLS/DTLS, controller frames plaintext on a
// second connection. All: everything over TLS/DTLS.
enum class Encryption : uint8_t { None = 0, Data = 1, All = 2 };

enum class Choice : uint8_t { Allow = 0, Prefer = 1, Disallow = 2 };

enum Cipher { kAes128Gcm, kAes256Gcm, kChaCha20Poly1305, kCipherCount };
enum Group { kP256MlKem768, kX25519MlKem768, kP384MlKem1024, kX25519, kP256, kP384, kGroupCount };
const char* CipherName(int cipher); // "AES-128-GCM", ...
const char* GroupName(int group);   // "P-256 + ML-KEM-768", ...
const char* EncryptionName(Encryption level);

struct EncryptionSettings {
	EncryptionSettings();
	Encryption level;
	// With force set, this level applies to everyone and conflicting peers are refused.
	bool force;
	// Preferred entries rank first, then allowed ones, each group in the enum order.
	Choice ciphers[kCipherCount];
	Choice groups[kGroupCount];
	// Host: PEM certificate (or full chain) and unencrypted PEM key. Empty: generated certificate.
	std::string certificateFile, privateKeyFile;
	// Host: use a generated certificate if the custom one cannot be loaded (reported in LobbyInfo).
	bool fallbackToGeneratedCertificate;
};

struct Setup {
	Setup();
	bool host;
	std::string nick;
	Transport transport;   // Host: the game's transport. Guest: must match the host's.
	uint16_t port;         // Host: listen port. Guest: port used when address has none.
	int inputDelay;        // -1 Auto (from ping), 0..kMaxDelay.
	bool allowRomTransfer;
	bool allowStateTransfer;
	EncryptionSettings encryption;
	uint8_t romSha[32];    // SHA-256 identity of the loaded ROM. All zero: none loaded (guest).

	// Host only.
	int maxPlayers;        // 2..4 including the host.
	bool separateDelay;    // Each player picks their own delay.
	bool allowSpectators;
	bool allowLateJoin;    // Players and spectators may join a running game.
	bool rollback;         // Rollback netplay; false selects delay-based play.
	int rollbackFrames;    // Rollback window, 1..kMaxRollbackFrames.
	bool pal;              // Auto delay counts 50 frames per second instead of 60.
	Bytes rom;             // ROM file for transfer. Needed only with allowRomTransfer.
	std::string title;     // Game name for the waiting-games list.
	std::string directory; // ZBattle II address ("host" or "host:port"). Empty: not listed.
	bool directoryTls;     // TLS directory port 7847 instead of plain 7846.
	std::string directoryTrustPem; // Extra trusted root for the TLS directory (testing).

	// Guest only.
	std::string address;   // "host" or "host:port".
	bool spectate;
	std::string expectedFingerprint; // From a TLS ZBattle II listing. Mismatch fails the join.
	// Called on the network thread when the host offers a ROM the guest has not loaded.
	// Return true and the path when a ROM with this SHA-256 is available locally.
	std::function<bool(const uint8_t sha[32], std::string& path)> findRom;
};

enum class Phase { Idle, Connecting, Lobby, Starting, Running, Ended };

struct PlayerInfo {
	PlayerInfo() : present(false), pingMs(-1), delayChoice(-1), delay(0), needsRom(false) {}
	bool present;
	std::string nick;
	int pingMs;            // -1 unknown
	int delayChoice;       // the player's choice, -1 Auto
	int delay;             // frames, final once the game runs
	bool needsRom;
};

struct PeerSecurity {
	std::string label;     // "Host", "Player 2", "Spectator 1"
	std::string transport; // "TCP" or "UDP"
	std::string security;  // "Plaintext" or "TLSv1.3  TLS13-AES128-GCM-SHA256  X25519MLKEM768[  + plaintext gameplay]"
};

struct LobbyInfo {
	LobbyInfo();
	Phase phase;
	bool host;
	int selfSlot;          // 0..3, kSpectatorSlot, or -1 before the host assigns one
	int maxPlayers;
	int players;           // connected players including the host
	int spectators;
	PlayerInfo slots[kMaxPlayers];
	bool separateDelay;
	bool starting;
	bool canStart;         // Host: StartGame would be accepted.
	Encryption encryption; // Agreed level once encryptionReady.
	bool encryptionReady;
	bool forcedByPeer;     // A peer's Force Encryption decides the level.
	std::string hostFingerprint;    // SHA-256 of the host certificate (hex), when TLS is used.
	bool customCertificateFailed;   // Host fell back to a generated certificate.
	std::string pendingFingerprint; // Guest: the host's custom certificate failed verification. Call ConfirmFingerprint.
	std::vector<PeerSecurity> connections;
	std::string directoryStatus;    // Host: "Listed", "Listing...", or an error.
	std::string error;
};

struct ChatLine {
	ChatLine() : slot(0) {}
	int slot;
	std::string nick;
	std::string text;
	// "<nick>: <text>", the form used for movie subtitles.
	std::string Format() const { return nick + ": " + text; }
};

struct ConfirmedFrame {
	ConfirmedFrame() : frame(0), activeMask(0) { pads[0] = pads[1] = pads[2] = pads[3] = 0; }
	uint32_t frame;
	uint8_t pads[kMaxPlayers];
	uint8_t activeMask;        // bit n: player n is connected and controls port n
	std::vector<ChatLine> chat;
	Bytes state;               // Host-initiated state load, applied before this frame runs.
};

struct StartData {
	Bytes settings; // Opaque emulation settings from the host (Stream A's format).
	Bytes save;     // Host battery save sent to everyone.
	Bytes state;    // Optional: start everyone from this state ("start from current state").
};

struct StartInfo {
	StartInfo();
	bool host, spectator;
	int selfSlot;
	int players;              // controller ports in use: 2 or more means the Four Score above 2
	uint32_t startFrame;      // first frame this peer runs (late joiners start later than 0)
	uint8_t delay[kMaxPlayers];
	bool rollback;
	int rollbackFrames;
	bool stateTransfer;       // Host may load states for everyone during play.
	Encryption encryption;
	Transport transport;
	uint8_t romSha[32];
	std::string localRomPath; // Guest: matching ROM found through Setup::findRom.
	Bytes rom;                // Guest: transferred ROM (verified against romSha).
	Bytes settings, save, state;
	std::string names[kMaxPlayers];
	std::string hostAddress;  // Guest: host address as dialed. Host: empty.
};

enum class EventType {
	LobbyChanged,   // GetLobby() changed
	LobbyChat,      // text: "<nick>: <message>" said before the game started
	Started,        // TakeStartInfo() is ready
	RosterChanged,  // a player joined or left a running game; slot and text (nick)
	TrustPrompt,    // guest: decide on LobbyInfo::pendingFingerprint
	CertificateFallback, // host: the custom certificate failed, a generated one is used
	Ended           // the session ended; text has the reason
};

struct Event {
	Event() : type(EventType::LobbyChanged), slot(-1) {}
	EventType type;
	int slot;
	std::string text;
};

// Per-frame interface used by the FrameController (rollback.h). Session implements it.
class FrameSource {
public:
	virtual ~FrameSource() {}
	// Local controller input for a frame (already including the input delay).
	virtual void SubmitInput(uint32_t frame, uint8_t pad) = 0;
	// The next confirmed frame in order, if one arrived.
	virtual bool TakeConfirmed(ConfirmedFrame& frame) = 0;
	// The session ended or failed.
	virtual bool Ended() const = 0;
	// Host: a late joiner needs the state before `frame`. Answer with ProvideJoinState.
	virtual bool JoinStateWanted(uint32_t& frame) { (void)frame; return false; }
	virtual void ProvideJoinState(uint32_t frame, const Bytes& state) { (void)frame; (void)state; }
};

class Session : public FrameSource {
public:
	Session();
	~Session();

	// Validates the setup and starts the network thread (host: listen; guest: connect).
	bool Begin(const Setup& setup);
	// Leaves the session and waits for the network thread. Safe to call repeatedly.
	void Close();

	Phase GetPhase() const;
	LobbyInfo GetLobby() const;
	std::string Error() const;
	bool PollEvent(Event& event);

	// Lobby.
	void SetInputDelay(int delay);       // -1 Auto, 0..kMaxDelay
	void SetSeparateDelay(bool enabled); // host
	bool CanStart() const;               // host
	bool StartGame(const StartData& data); // host
	void ConfirmFingerprint(bool trusted); // guest, after EventType::TrustPrompt

	// Lobby and game. Spectators cannot chat.
	void SendChat(const std::string& text);

	// Game.
	bool TakeStartInfo(StartInfo& info);
	bool IsHost() const;
	bool Spectating() const;
	bool StatesAllowed() const;
	// Host: load this state on every peer at the next confirmed frame. Requires StatesAllowed().
	bool RequestStateLoad(const Bytes& state);
	// Waits up to ms for a confirmed frame or the end of the session.
	bool WaitConfirmed(unsigned ms);

	// FrameSource
	void SubmitInput(uint32_t frame, uint8_t pad);
	bool TakeConfirmed(ConfirmedFrame& frame);
	bool Ended() const;
	bool JoinStateWanted(uint32_t& frame);
	void ProvideJoinState(uint32_t frame, const Bytes& state);

	struct Impl;
private:
	std::unique_ptr<Impl> impl_;
	Session(const Session&);
	Session& operator=(const Session&);
};

// SHA-256 identity of a ROM file as used by FCEUXK: the whole file, except that a 16-byte
// fwNES header ("FDS\x1a") is skipped for FDS images.
void RomIdentity(const uint8_t* data, size_t size, uint8_t sha[32]);

// True when this build supports TLS/DTLS (wolfSSL).
bool EncryptionAvailable();

// Frames of input delay for a round-trip time, as VirtuaNES-K's Auto delay.
int AutomaticDelay(int pingMs, bool pal);

} // namespace net
} // namespace fceuxk

#endif
