// FCEUXK native netplay: small public helpers and default settings.
// Copyright (C) 2026 the FCEUXK authors. GPL-2.0-or-later (see COPYING); GPL-3.0-or-later when
// linked with wolfSSL. Ported from VirtuaNES-K's KNet.cpp by the same author.

#include "net.h"
#include "netutil.h"
#include "tls.h"

#include <string.h>

namespace fceuxk {
namespace net {

EncryptionSettings::EncryptionSettings()
	: level(Encryption::None), force(false), fallbackToGeneratedCertificate(true) {
	for (int i = 0; i < kCipherCount; ++i) ciphers[i] = Choice::Allow;
	for (int i = 0; i < kGroupCount; ++i) groups[i] = Choice::Allow;
}

Setup::Setup()
	: host(false), transport(Transport::Tcp), port(kDefaultPort), inputDelay(-1), allowRomTransfer(false),
	  allowStateTransfer(false), maxPlayers(2), separateDelay(false), allowSpectators(false), allowLateJoin(false),
	  startFromState(false), rollback(false), rollbackFrames(kDefaultRollbackFrames), pal(false), loopbackOnly(false),
	  directoryTls(false), spectate(false) {
	memset(romSha, 0, sizeof(romSha));
}

LobbyInfo::LobbyInfo()
	: phase(Phase::Idle), host(false), selfSlot(-1), maxPlayers(0), port(0), transport(Transport::Tcp), rollback(false),
	  players(0), spectators(0), separateDelay(false), starting(false), canStart(false), encryption(Encryption::None),
	  encryptionReady(false), forcedByPeer(false), customCertificateFailed(false) {}

StartInfo::StartInfo()
	: host(false), spectator(false), selfSlot(0), players(0), startFrame(0), activeMask(0), rollback(false),
	  rollbackFrames(kDefaultRollbackFrames), stateTransfer(false), encryption(Encryption::None), transport(Transport::Tcp) {
	memset(delay, 0, sizeof(delay));
	memset(romSha, 0, sizeof(romSha));
}

const char* CipherName(int cipher) {
	static const char* const names[kCipherCount] = { "AES-128-GCM", "AES-256-GCM", "ChaCha20-Poly1305" };
	return cipher >= 0 && cipher < kCipherCount ? names[cipher] : "";
}

const char* GroupName(int group) {
	static const char* const names[kGroupCount] = {
		"P-256 + ML-KEM-768", "X25519 + ML-KEM-768", "P-384 + ML-KEM-1024", "X25519", "P-256", "P-384"
	};
	return group >= 0 && group < kGroupCount ? names[group] : "";
}

const char* EncryptionName(Encryption level) {
	switch (level) {
	case Encryption::Data: return "Data";
	case Encryption::All: return "All";
	default: return "None";
	}
}

void RomIdentity(const uint8_t* data, size_t size, uint8_t sha[32]) {
	if (size >= 16 && data && !memcmp(data, "FDS\x1a", 4)) {
		data += 16;
		size -= 16;
	}
	util::Sha256Digest(data, size, sha);
}

bool EncryptionAvailable() { return TlsAvailable(); }

int AutomaticDelay(int pingMs, bool pal) {
	if (pingMs <= 1) return 0;
	const int frames = (pingMs * (pal ? 50 : 60) + 999) / 1000 + 1;
	return frames > kMaxDelay ? kMaxDelay : frames;
}

} // namespace net
} // namespace fceuxk
