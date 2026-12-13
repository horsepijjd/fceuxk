# FCEUXK native netplay library (`src/fceuxk/net`)

Portable netplay for FCEUXK: host/join with 2 to 4 players and spectators, TCP or reliable UDP,
delay-based or rollback play, ROM/state/battery/settings transfer, chat, TLS 1.3/DTLS 1.3 through
wolfSSL, and ZBattle II waiting-game listings. Design and protocol flow are ported from
VirtuaNES-K's `KNet`/`KUdp` by the same author. The protocol is FCEUXK's own: it is not
compatible with stock FCEUX (fceu-server) or VirtuaNES-K, and both are told so.

The library uses Winsock or POSIX sockets, its public headers contain no platform types, and it
never touches FCEUX globals. The emulator is driven only through callbacks.

| File | Contents |
| --- | --- |
| `net.h` | Public API: `Setup`, `Session`, `LobbyInfo`, `StartInfo`, events, `ListGames`, helpers |
| `rollback.h` | Public API: `FrameController` and `FrameCallbacks` (per-frame driver) |
| `session.cpp`, `protocol.h` | Lobby, admission, encryption negotiation, transfers, frame exchange |
| `tls.*` | wolfSSL TLS 1.3/DTLS 1.3 links, generated and custom certificates (internal) |
| `udp.*` | Reliable ordered streams over UDP (internal) |
| `socket.*`, `netutil.*` | Sockets, buffered links, SHA-256, byte packing, random numbers (internal) |
| `directory.*` | ZBattle II directory client (internal) |

Only include `net.h` and `rollback.h` from GUI code.

## Building

- Win32 (`vc/vc14_fceux.vcxproj`): run `scripts\build-wolfssl.ps1 -Platform Win32|x64
  -Configuration Release|Debug` once per platform/configuration (needs the `third_party/wolfssl`
  submodule). The project links `build\wolfssl\<Platform>\<Release|Debug>\wolfssl.lib` plus
  `crypt32.lib` and `advapi32.lib`, and stops with an error naming the command when the library is
  missing. PublicRelease uses the Release library.
- CMake (`src/CMakeLists.txt`): `FCEUXK_BUNDLED_WOLFSSL` (default `ON`) builds the submodule with
  the same feature set; `OFF` uses a system wolfSSL found as a CMake package (`wolfssl::wolfssl`)
  or through pkg-config. `tls.cpp` refuses to compile against a wolfSSL that lacks TLS 1.3,
  DTLS 1.3, ML-KEM, X25519, AES-GCM, ChaCha20, SHA-384, certificate/key generation, SNI, system CA
  loading, `OPENSSL_EXTRA` or `WOLFSSL_TICKET_NONCE_MALLOC` (session ticket nonces longer than 8
  bytes; rustls servers such as ZBattle II's TLS listener send 32-byte nonces, which wolfSSL's
  default buffer rejects after the handshake).
- Only `tls.cpp` includes wolfSSL headers and needs `FCEUXK_HAVE_WOLFSSL`. Without it the library
  still builds; `EncryptionAvailable()` is then false and Data/All are refused.
- Tests: `tests/fceuxk-net/build.ps1 -Platform x64 -Run` (Windows) and
  `tests/fceuxk-net/build.sh <cmake-build>/wolfssl` (Linux/macOS, after
  `cmake --build <cmake-build> --target wolfssl`). See "Tests" below.

## Threads and blocking

`Session::Begin` starts one network thread per session. Every `Session` method is thread-safe and
returns immediately, except `Close`, `WaitConfirmed` and the free function `ListGames` (a few
seconds at most; call it from a worker or accept a short UI pause). `FrameController` is not
thread-safe: call it from the emulation thread only. Callbacks run on the thread that calls
`Tick`, except `Setup::findRom`, which runs on the network thread.

## Usage

### 1. Setup and Begin

```cpp
using namespace fceuxk::net;
Setup s;                          // defaults: guest, TCP, port 4046, Auto delay, encryption None
s.host = true;
s.nick = netplayNick;             // UTF-8, cut to kNickLimit bytes
s.transport = Transport::Udp;     // guests must pick the same transport as the host
s.port = 4046;                    // host: 0 picks a free port (LobbyInfo::port reports it)
s.inputDelay = -1;                // -1 Auto (from ping), else 0..kMaxDelay frames
s.allowRomTransfer = true;        // ROM transfer happens only if host and every guest allow it
s.allowStateTransfer = true;      // needed to start from a state, late join and host state loads
RomIdentity(romFile, romSize, s.romSha); // guests: all zero when no ROM is loaded
// host only
s.maxPlayers = 4;                 // 2..4 including the host
s.separateDelay = false;          // 3-4 players: each player picks their own delay
s.allowSpectators = true;
s.allowLateJoin = true;
s.startFromState = false;         // StartGame must then carry StartData::state
s.rollback = true;                // false: delay-based play
s.rollbackFrames = 8;             // 1..kMaxRollbackFrames
s.pal = isPal;                    // Auto delay counts 50 frames per second
s.rom = romFileBytes;             // only needed with allowRomTransfer (<= kRomLimit)
s.title = gameTitle;              // waiting-games list
s.directory = "zbattle.example";  // ZBattle II, empty: not listed
s.directoryTls = true;            // 7847 with system roots; required when encryption is not None
// guest only
s.address = "203.0.113.5:4046";
s.spectate = false;
s.expectedFingerprint = listed.fingerprint; // from a TLS ListGames row, else empty
s.findRom = [](const uint8_t sha[32], std::string& path) { return romCatalogLookup(sha, path); };
// encryption (both sides)
s.encryption.level = Encryption::Data;       // None, Data or All
s.encryption.force = false;
s.encryption.ciphers[kChaCha20Poly1305] = Choice::Prefer; // Allow / Prefer / Disallow
s.encryption.groups[kP256] = Choice::Disallow;
s.encryption.certificateFile = "";          // host: PEM certificate or chain; empty: generated
s.encryption.privateKeyFile = "";           // host: unencrypted PEM key (may be the same file)
s.encryption.fallbackToGeneratedCertificate = true;

Session session;
if (!session.Begin(s)) showError(session.Error());
```

`Begin` validates the setup. For a host it also creates the certificate and opens the listening
socket, so port-in-use and certificate errors come back from `Begin` itself. A guest's connection
errors arrive later as `EventType::Ended` with `Error()`.

### 2. Lobby polling (UI timer, e.g. every 50-100 ms)

```cpp
Event e;
while (session.PollEvent(e)) {
	switch (e.type) {
	case EventType::LobbyChanged:  break;                 // re-read GetLobby()
	case EventType::LobbyChat:     addChatLine(e.text); break; // "<nick>: <message>"
	case EventType::TrustPrompt:   askUser(session.GetLobby().pendingFingerprint); break;
	case EventType::CertificateFallback: warn(e.text); break;  // host
	case EventType::Started:       beginGame(); break;    // see step 3
	case EventType::RosterChanged: break;                 // running game: slot e.slot joined (e.text nick) or left
	case EventType::Ended:         showEnded(e.text); break;
	}
}
LobbyInfo lobby = session.GetLobby();
```

`LobbyInfo` holds the phase, own slot (`0` host, `1..3` player, `kSpectatorSlot` spectator,
`-1` before admission), players and spectators, per-slot nick/ping/delay choice/final delay/needs
ROM, the encryption level that applies now and whether it is locked (`encryptionReady`), whether a
peer's Force Encryption decides it (`forcedByPeer`), the host certificate fingerprint, the
connection report (`connections`: one `PeerSecurity` per connection with label, transport and
security text such as `TLSv1.3  TLS13-AES128-GCM-SHA256  SecP256r1MLKEM768  + plaintext gameplay`),
the ZBattle II status (`directoryStatus`: `Listing...`, `Listed`, `Closed` or an error) and
`canStart`.

Lobby calls: `SetInputDelay(-1|0..20)`, `SetSeparateDelay(bool)` (host), `SendChat(text)`
(players, not spectators), `ConfirmFingerprint(bool)` after `TrustPrompt` (guest),
`CanStart()` and `StartGame(StartData)` (host).

```cpp
StartData d;
d.settings = sessionSettingsBlob(); // Stream A's opaque settings, <= kSettingsLimit
d.save = batteryRamOrFdsDiff();     // <= kSaveLimit, empty when the game has none
d.state = startState;               // only with Setup::startFromState, <= kStateLimit
session.StartGame(d);               // false: not startable now or a blob is too large
```

### 3. Starting the game

On `EventType::Started` (every peer, host included):

```cpp
StartInfo info;
session.TakeStartInfo(info);
```

- Guest ROM: `info.rom` (transferred, SHA-256 already verified), else `info.localRomPath` (from
  `findRom`), else the ROM already loaded (its identity equals `info.romSha`).
- Apply `info.settings` (host's settings for the session), then the battery `info.save`. Guests keep
  it in memory only and must not write `.sav` files.
- Ports: `info.players` controller ports are in use; 3 or 4 means the Four Score. Each peer feeds
  its local player-1 pad; `info.selfSlot` is the port it controls (spectators control none).
- `info.names[0..3]` are the player nicknames for movie authors; `info.hostAddress` is the address
  a guest dialed (for `comment netplay <host address>`).
- `info.state` (start state or late-join state) is loaded by `FrameController::Start` through
  `loadHostState`. `info.startFrame` is the first frame this peer runs (late joiners start later).

```cpp
FrameController controller;
FrameCallbacks cb;
cb.saveState     = [](uint32_t frame, Bytes& out) { return saveMemoryState(out); };
cb.loadState     = [](uint32_t frame, const Bytes& in) { return loadMemoryState(in); };
cb.loadHostState = [](uint32_t frame, const Bytes& in) { return loadMemoryState(in); }; // optional
cb.runSilent     = [](uint32_t f, const uint8_t pads[4], uint8_t mask) { emulateFrame(pads, mask, /*present*/ false); };
cb.runVisible    = [](uint32_t f, const uint8_t pads[4], uint8_t mask) { emulateFrame(pads, mask, true); };
cb.confirmed     = [](const ConfirmedFrame& f) { recordMovieFrame(f.pads); for (auto& c : f.chat) addSubtitle(f.frame, c.Format()); };
cb.captureSave   = [](Bytes& save) { save = batteryRamOrFdsDiff(); }; // host, for late joiners
controller.Start(session, info, cb);
```

### 4. Per-frame calls

Call once per emulated frame period on the emulation thread:

```cpp
switch (controller.Tick(localPlayer1Pad, waitMs)) {
case TickResult::Ran:     break;              // one frame was presented
case TickResult::Stalled: redrawLastFrame(); break; // waiting for remote input
case TickResult::Ended:   endNetplay(session.Error()); break;
case TickResult::Failed:  endNetplay(controller.Error()); break;
}
```

`waitMs` bounds how long `Tick` waits for remote input before it reports `Stalled` (0 polls; a
few milliseconds keeps the frame pacing smooth). `pads` are standard NES pad bytes in FCEUX bit
order as the peers submitted them; `mask` bit n means player n is connected and controls port n
(ports of absent players read 0).

Delay-based mode runs a frame only once its input is confirmed by the host; each peer's local
input is scheduled `delay` frames ahead. Rollback mode (`StartInfo::rollback`, never for
spectators) runs ahead with predicted input (its own pad, and the last confirmed pads of the other
players), saves a state per frame,
and when confirmed input differs it loads the state of the first wrong frame and re-runs the
frames with `runSilent`. It runs at most `rollbackFrames` frames past the last confirmed frame and
reports `Stalled` beyond that (stall fallback). `confirmed` is called once per frame in order,
after that frame ran with its final input, so movies and subtitles never contain predicted input.

`ConfirmedFrame::state` is non-empty when the host loaded a state for everyone; the controller
loads it through `loadHostState` before that frame runs. The host requests this with
`session.RequestStateLoad(state)`, which only works when `StatesAllowed()` (the host and every
guest allowed state transfer at start).

Chat during the game: `session.SendChat(text)` (players and host; spectators cannot chat). Lines
arrive in `ConfirmedFrame::chat` on every peer at the same frame; `Format()` gives
`<nick>: <message>` for `subtitle <frame> <text>` movie lines.

Late join (host side) is automatic: the controller answers `JoinStateWanted` with the state at the
requested frame and `captureSave`. The host stops confirming frames until the state is supplied,
so a late join pauses everyone for a moment.

Leaving: `session.Close()` (blocks briefly to say goodbye). Without late join, a player leaving
ends the game for everyone; with late join their port reads 0 and `RosterChanged` reports it.

### 5. Encryption and the connection report

- Levels: `None` (plaintext), `Data` (lobby, transfers and chat over TLS/DTLS; controller frames on
  a second, plaintext connection), `All` (everything over TLS/DTLS). TCP uses TLS 1.3; UDP uses DTLS
  1.3 records carried over the reliable UDP stream.
- Without Force Encryption the host's level applies. A peer with Force Encryption makes its level
  apply to everyone (`LobbyInfo::forcedByPeer`); a conflicting forced level from the host, another
  guest or a running game refuses the joiner with `The forced encryption level conflicts ...`.
  A plaintext-only peer (no TLS support) can only join while the level is None.
- Every connection still starts with TLS when both builds support it, so the level can change
  until the game starts. At start the level is locked and the connections are rearranged.
- Algorithms: entries marked Prefer rank first, then Allow, each in enum order (VirtuaNES-K's
  ranking: AES-128-GCM, AES-256-GCM, ChaCha20-Poly1305; P-256+ML-KEM-768, X25519+ML-KEM-768,
  P-384+ML-KEM-1024, X25519, P-256, P-384). A host without preferred ciphers follows the guest's
  order. The guest sends key shares for its preferred groups (or its first two). No common cipher
  or group fails the join with a message that says so.
- Certificates: the host uses a fresh self-signed ECDSA P-256 certificate per lobby (guests trust
  it on first use) or a custom PEM certificate/key. If the custom one cannot be loaded the host
  falls back to a generated one (`CertificateFallback`, `customCertificateFailed`) unless
  `fallbackToGeneratedCertificate` is false, in which case `Begin` fails. A guest verifies a custom
  certificate against the system roots and the host name; if that fails it gets `TrustPrompt` with
  the SHA-256 fingerprint and continues after `ConfirmFingerprint(true)`. A fingerprint from a TLS
  ZBattle II listing (`expectedFingerprint`) must match exactly.
- No root-CA management and no fallback entropy: system roots and the system RNG only.

### 6. ZBattle II

Hosting: set `Setup::directory` (and `directoryTls`). The session publishes the game on its own
thread and keeps it alive (`PING`, `COUNT <players>`); `LobbyInfo::directoryStatus` reports
progress. The listing is removed when the game starts or the session closes; a game that allows
late joins stays listed while it runs, with its player count, because ZBattle II lists games
with open seats. Encrypted games must
use the TLS directory. The directory only accepts game ports from 1024 up.

The session speaks ZBattle II's FCEUXK protocol (ZBattle II 0.2.0 or newer, `src/fceuxk.rs`,
documented in its `DIRECTORY.md`), separate from VirtuaNES-K's verbs on the same ports:

```text
FKHOST1 <port> <limit> <tcp|udp> <encryption 0-2> <force 0|1> <fingerprint|-> <version> <hex title> <hex nick>
  -> VERIFY <proof> (TCP) or VERIFY <proof> <cookie> (UDP), port check, then OK / ERR_PORT / ERR
FKLIST1
  -> GAME <address> <players> <limit> <tcp|udp> <encryption> <force> <fingerprint|-> <version> <hex title> <hex nick> ... END
```

Over a plain connection the host sends level 0 and no fingerprint, and the plain list holds only
unencrypted games without fingerprints. The port check is `FKPROBE1\n` on a TCP connection to the
game port or `FKPROBE1\t<cookie>\n` in a UDP datagram, answered with `FKPROOF1\t<proof>\n`.
VirtuaNES-K's `VNPROBE` is not answered, so neither emulator can list the other's port.

Listing:

```cpp
std::vector<ListedGame> games;
std::string error;
if (ListGames("zbattle.example", /*tls*/ true, games, error)) {
	// address, players, maxPlayers, title, nick, encryption, forced, fingerprint, transport
}
```

Join a row with `Setup::address = game.address`, `transport = game.transport`, and
`expectedFingerprint = game.fingerprint`.

Join links: `IsJoinLink(text)` checks for the `fceuxk://` scheme, and
`ParseJoinLink(link, address, transport, error)` accepts `fceuxk://host:port[/][?transport=udp|tcp]`
(DNS name, IPv4 or bracketed IPv6 host; port 1024 to 65535) as used by ZBattle II's web listing.
The Win32 and Qt front ends open Network Play in Join mode with the link's address and transport.

### Other helpers

`RomIdentity(data, size, sha)` (SHA-256 of the file, skipping a 16-byte fwNES `FDS\x1a` header),
`EncryptionAvailable()`, `AutomaticDelay(pingMs, pal)` (`ceil(ping * fps / 1000) + 1`, 0 for
ping <= 1 ms, at most 20), `CipherName`, `GroupName`, `EncryptionName`.

## Limits

| Item | Limit |
| --- | --- |
| Players / spectators | 4 / 8 |
| Input delay | 0..20 frames (`-1` Auto) |
| Rollback window | 1..16 frames (default 8) |
| ROM / state / battery save / settings | 8 MiB / 4 MiB / 1 MiB / 64 KiB |
| Chat message / nickname / title | 160 / 32 / 160 bytes (UTF-8, control characters removed) |
| Incoming connections being admitted | 16 |

Every length, count, slot index and frame number read from the network is checked before use;
a violation ends that connection.

## Wire protocol

All integers are little-endian. `str8` is a one-byte length followed by that many bytes;
`blob` is a four-byte length followed by the data.

### Transports

- TCP: one TCP connection per link.
- UDP: one UDP socket on the host's game port carries every guest connection; each guest
  connection uses its own local port. Datagrams start with `FKU1`, a type (Open, Opened, Data,
  Ack, Close, KeepAlive), an 8-byte random connection id and a 32-bit sequence number; Data
  carries up to 1150 bytes. Data is acknowledged, retransmitted with backoff (window 64),
  reordered and deduplicated, so the session sees an ordered byte stream. Connections time out
  after 30 s without traffic and segments after 15 s without acknowledgment.
- TLS (TCP): TLS 1.3 records on the stream. DTLS (UDP): DTLS 1.3 records, each prefixed with a
  two-byte length, on the reliable stream (MTU 1150).

### Preamble

Each connection starts with 12 bytes from the guest: `FCEUXKNP`, version `1`, purpose, `0`, `0`.
Purposes: `0` plaintext lobby, `1` TLS lobby, `2` game connection (followed by a 32-byte token).
The host answers with 12 bytes: `FCEUXKNP`, `1`, status, `0`, `0`. Statuses: `0` OK, `1` no TLS
(continue in plaintext), `2` different version, `3` plaintext refused, `4` unknown token.
On the game port the host also answers ZBattle II's `FKPROBE1\n` (TCP) and
`FKPROBE1\t<cookie>\n` (UDP) checks, and replies to a VirtuaNES-K Hello with VirtuaNES-K's
"different version" Welcome. A guest that receives anything other than the magic reports that
the host is not running FCEUXK netplay.

### Messages

After the preamble (and TLS handshake), each message is `u8 type, u32 length, body`. A type
outside the table or a length over its limit (ROM blob 8 MiB + 16, extras 4 MiB + 4096,
start 1024, others 2048 bytes) ends the connection.

| # | Message | Direction | Body |
| --- | --- | --- | --- |
| 1 | Ping | host to guest | u32 token |
| 2 | Pong | guest to host | u32 token |
| 3 | Policy | guest to host | u8 forced level, 255 if not forced |
| 4 | PolicyReply | host to guest | u8 level that applies now |
| 5 | Reject | host to guest | u8 code, str8 text |
| 6 | Hello | guest to host | u16 version, u8 flags (1 ROM transfer, 2 state transfer, 4 spectate), sha[32] ROM identity, str8 nick, i8 delay choice (-1 Auto) |
| 7 | RomOffer | host to guest | sha[32] host ROM identity |
| 8 | RomChoice | guest to host | u8 1 = has the ROM (found through `findRom`), 0 = needs a transfer |
| 9 | Admitted | host to guest | u8 slot (1..3, or 4 = spectator) |
| 10 | Lobby | host to guest | u8 your slot, u8 max players, u8 flags (1 separate delay, 2 starting, 4 rollback, 8 level locked, 16 forced by peer, 32 late join, 64 spectators), u8 level, u8 players, u8 spectators, 4 x (u8 present, str8 nick, u16 ping ms or 0xffff, i8 delay choice, u8 final delay, u8 needs ROM) |
| 11 | Delay | guest to host | i8 delay choice |
| 12 | LobbyChat | guest to host: str8 text; host to guest: u8 slot, str8 nick, str8 text |
| 13 | Transport | host to guest | u8 locked level [+ token[32] unless All] |
| 14 | TransportReady | host to guest | u8 locked level |
| 15 | Start | host to guest | u32 start frame, u8 slot, u8 ports, u8 active mask, u8 delay[4], u8 rollback, u8 rollback frames, u8 state transfer, u8 level, u8 transport, sha[32], 4 x str8 names |
| 16 | Blob | host to guest | u8 kind (1 ROM, 2 settings, 3 battery save, 4 state), blob |
| 17 | StartDone | host to guest | empty |
| 18 | Input | guest to host | u32 frame, u8 pad |
| 19 | Frame | host to guest | u32 frame, u8 pads[4], u8 active mask, u8 flags (1 = Extras precede this frame) |
| 20 | Extras | host to guest | u32 frame, u8 count (<= 16), count x (u8 slot, str8 nick, str8 text), blob state |
| 21 | Chat | guest to host | str8 text |
| 22 | Roster | host to guest | u8 slot, str8 nick (empty: the player left) |
| 23 | End | either | str8 reason |

Reject codes: 1 no matching ROM, 2 state transfer required, 3 version, 4 full, 5 no spectators,
6 already started (no late join), 7 encryption conflict, 8 another player needs a ROM transfer,
9 protocol error.

### Flow

1. Admission: preamble; TLS handshake when both sides support TLS (the guest then checks the
   certificate: listing pin, generated certificate, system roots, or the trust prompt); Policy and
   PolicyReply (Force Encryption resolution); Hello; RomOffer and RomChoice when the ROM identities
   differ. The host admits (Admitted + Lobby) or rejects. ROM transfer is admitted only when the
   host, the joining guest and every admitted guest enabled it; a guest without it is refused while
   another admitted guest needs a ROM.
2. Lobby: the host sends Lobby on every change and once a second, Ping once a second; guests send
   Delay and LobbyChat.
3. Start: the host locks the level and sends Transport. For None and Data the guest opens a game
   connection (purpose 2 with the token); for None that plaintext connection replaces the TLS lobby
   connection, for Data it carries Input and Frame while the TLS connection carries everything else.
   TransportReady confirms. Then Start, Blobs (the ROM only to guests that need it), StartDone.
   Final delays: the chosen delay, or Auto from the highest ping (each player's own ping with
   separate delays), minus half the rollback window in rollback mode.
4. Game: each player sends Input for frame `n + delay`; the host confirms a frame once it has
   every connected player's input and sends Frame (plus Extras for chat and host state loads) to
   every running player and spectator. Late joiners get Start with a later start frame, the state
   at that frame and the host's battery save; the other players get Roster.
5. End: End with a reason, or a closed connection.

## Tests

`tests/fceuxk-net/net_test.cpp` runs hosts, guests and spectators in one process over 127.0.0.1
with a fake deterministic emulator (a hash of every frame's input) and a fake ZBattle II
directory, and checks that every peer computes the same hash for every confirmed frame. Groups
(`fceuxk-net-test <group>`): `games`, `policies`, `force`, `certificates`, `refusals`, `state`,
`directory`, `foreign`.
