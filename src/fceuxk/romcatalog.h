// FCEUXK - ROM folder catalog and ROM identity (Kaillera game list, netplay auto-open, ROM transfer).
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
//
// Identity rule: SHA-256 of the ROM file bytes (.nes/.unf/.unif as stored; for a .zip, the single
// ROM inside it). FDS images that start with the 16-byte fwNES "FDS\x1a" header are hashed without
// the header, so they match No-Intro's headerless FDS entries.
//
// Thread safety: every function here may be called from any thread, except FK_RomGetLoaded and
// FK_RomCatalogAddLoaded, which read the emulator's loaded game and must run on the emulation thread.

#ifndef FCEUXK_ROMCATALOG_H
#define FCEUXK_ROMCATALOG_H

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

struct FK_RomEntry
{
	std::string path;      // UTF-8 path of the file (the .zip for zipped ROMs)
	uint8_t sha256[32];    // identity hash (see rule above)
	uint32_t crc32;        // CRC-32 of the same bytes
	uint32_t size;         // number of hashed bytes
	std::string title;     // No-Intro name, else "<file name without extension> [CRC32]"
	bool fds;
	bool sessionOnly;      // added with FK_RomCatalogAddLoaded; never written to the cache

	FK_RomEntry();
};

// Folder scanned recursively. Drivers set it at startup (default: FCEUX's ROM directory, or
// "roms" beside the executable). The cache file is "rom-list.cache" beside the config file.
void FK_RomCatalogSetFolder(const std::string &folder);
std::string FK_RomCatalogGetFolder(void);
void FK_RomCatalogSetCacheFile(const std::string &path);

// Rescans the folder. Unchanged files (same size and modification time) come from the cache;
// new or changed files are hashed; removed files are dropped. The cache is rewritten when anything
// changed. Set *cancel to true from another thread to stop early (the old list is then kept).
// Returns the number of entries.
size_t FK_RomCatalogScan(const volatile bool *cancel = NULL);

// Snapshot of all entries (scanned and session-only), sorted by title.
std::vector<FK_RomEntry> FK_RomCatalogList(void);
bool FK_RomCatalogFind(const uint8_t sha256[32], FK_RomEntry *out);

// Hashes a ROM image held in memory. Returns false if the bytes are not an NES/UNIF/FDS image.
bool FK_RomHashImage(const uint8_t *data, size_t size, FK_RomEntry *out);
// Title for an identity: No-Intro name, else "<stem of path> [CRC32]".
std::string FK_RomTitle(const uint8_t sha256[32], uint32_t crc32, uint32_t size, const std::string &path);
// Reads a ROM file: plain file, or a .zip holding exactly one ROM. Limit: FK_ROM_SIZE_LIMIT bytes.
#define FK_ROM_SIZE_LIMIT (32u * 1024u * 1024u)
bool FK_RomReadFile(const std::string &path, std::vector<uint8_t> &bytes);

// The game currently loaded in the emulator.
struct FK_LoadedRom
{
	bool valid;
	FK_RomEntry entry;           // path = FCEUX's loaded path ("archive|file" for archives)
	std::vector<uint8_t> bytes;  // ROM file bytes as loaded (only if requested); used for ROM transfer
	FK_LoadedRom() : valid(false) {}
};
// Hashes the loaded ROM from the file it was loaded from (archives included), so ROMs outside the
// ROM folder work. The identity is cached until the game is closed.
bool FK_RomGetLoaded(FK_LoadedRom *out, bool wantBytes);
// Adds the loaded ROM to the catalog as a session-only entry (if not already listed).
bool FK_RomCatalogAddLoaded(void);
// Called by the core when a game is loaded or closed (drops the cached identity).
void FK_RomCatalogOnGameChanged(void);

#endif
