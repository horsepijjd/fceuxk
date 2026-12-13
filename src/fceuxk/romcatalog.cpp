// FCEUXK - ROM folder catalog and ROM identity.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
// The catalog cache follows the VirtuaNES-K rom-list.cache design (KData.cpp) by the same author.

#include "romcatalog.h"
#include "romdb.h"
#include "sha256.h"
#include "fsutil.h"

#include "../types.h"
#include "../fceu.h"
#include "../file.h"
#include "../git.h"

#include <zlib.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <string.h>

FK_RomEntry::FK_RomEntry() : crc32(0), size(0), fds(false), sessionOnly(false)
{
	memset(sha256, 0, sizeof(sha256));
}

namespace
{
const char kCacheMagic[8] = { 'F', 'K', 'R', 'O', 'M', 'C', '1', 0 };
const size_t kMaxEntries = 65536;
const size_t kMaxZipFile = 64u * 1024u * 1024u;
const int kMaxDepth = 16;

struct Cached
{
	uint64_t fileSize;
	int64_t mtime;
	bool notRom;          // remembered so unreadable files are not reopened every scan
	FK_RomEntry entry;
};

std::mutex catalogMutex;      // guards everything below
std::string romFolder;
std::string cacheFile;
std::map<std::string, Cached> scanned;      // by path
std::vector<FK_RomEntry> sessionEntries;

std::mutex scanMutex;         // one scan at a time

uint16_t Le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t Le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

bool IsRomExtension(const std::string &ext)
{
	return ext == ".nes" || ext == ".fds" || ext == ".unf" || ext == ".unif";
}

bool LooksLikeRom(const uint8_t *data, size_t size)
{
	if (size >= 4 && (!memcmp(data, "NES\x1a", 4) || !memcmp(data, "FDS\x1a", 4) || !memcmp(data, "UNIF", 4)))
		return true;
	return size >= 15 && !memcmp(data + 1, "*NINTENDO-HVC*", 14);
}
// Minimal reader for a .zip that holds exactly one ROM (stored or deflated, no zip64).
// The archive is read into memory first so UTF-8 paths work on every platform.
bool ReadSingleRomZip(const std::vector<uint8_t> &zip, std::vector<uint8_t> &out)
{
	const size_t n = zip.size();
	if (n < 22)
		return false;
	// End of central directory: last 22..65557 bytes.
	size_t eocd = std::string::npos;
	const size_t lowest = n > 65557 ? n - 65557 : 0;
	for (size_t i = n - 22 + 1; i-- > lowest;)
	{
		if (Le32(&zip[i]) == 0x06054b50) { eocd = i; break; }
	}
	if (eocd == std::string::npos)
		return false;
	const uint16_t entries = Le16(&zip[eocd + 10]);
	const uint32_t cdSize = Le32(&zip[eocd + 12]);
	const uint32_t cdOffset = Le32(&zip[eocd + 16]);
	if ((uint64_t)cdOffset + cdSize > eocd)
		return false;

	size_t pos = cdOffset, found = 0;
	uint16_t method = 0;
	uint32_t crc = 0, compSize = 0, rawSize = 0, localOffset = 0;
	for (uint16_t e = 0; e < entries; e++)
	{
		if (pos + 46 > eocd || Le32(&zip[pos]) != 0x02014b50)
			return false;
		const uint16_t nameLen = Le16(&zip[pos + 28]);
		const uint16_t extraLen = Le16(&zip[pos + 30]);
		const uint16_t commentLen = Le16(&zip[pos + 32]);
		if (pos + 46 + nameLen > eocd)
			return false;
		const std::string name(reinterpret_cast<const char *>(&zip[pos + 46]), nameLen);
		if (!name.empty() && name[name.size() - 1] != '/' && IsRomExtension(FK_PathExtensionLower(name)))
		{
			found++;
			method = Le16(&zip[pos + 10]);
			crc = Le32(&zip[pos + 16]);
			compSize = Le32(&zip[pos + 20]);
			rawSize = Le32(&zip[pos + 24]);
			localOffset = Le32(&zip[pos + 42]);
		}
		pos += 46 + (size_t)nameLen + extraLen + commentLen;
	}
	if (found != 1 || rawSize == 0 || rawSize > FK_ROM_SIZE_LIMIT || (method != 0 && method != 8))
		return false;
	if ((uint64_t)localOffset + 30 > n || Le32(&zip[localOffset]) != 0x04034b50)
		return false;
	const size_t dataStart = (size_t)localOffset + 30 + Le16(&zip[localOffset + 26]) + Le16(&zip[localOffset + 28]);
	if ((uint64_t)dataStart + compSize > n)
		return false;

	out.assign(rawSize, 0);
	if (method == 0)
	{
		if (compSize != rawSize)
			return false;
		memcpy(&out[0], &zip[dataStart], rawSize);
	}
	else
	{
		z_stream z;
		memset(&z, 0, sizeof(z));
		if (inflateInit2(&z, -MAX_WBITS) != Z_OK)
			return false;
		z.next_in = const_cast<Bytef *>(&zip[dataStart]);
		z.avail_in = compSize;
		z.next_out = &out[0];
		z.avail_out = rawSize;
		const int r = inflate(&z, Z_FINISH);
		const bool ok = r == Z_STREAM_END && z.total_out == rawSize;
		inflateEnd(&z);
		if (!ok)
			return false;
	}
	return FK_Crc32(0, &out[0], out.size()) == crc;
}
// ---- rom-list.cache ------------------------------------------------------------------------
// "FKROMC1\0", uint32 romdb revision, uint32 count, then per entry:
// uint16 pathLen, path, uint64 fileSize, int64 mtime, uint8 flags (1 = FDS, 2 = not a ROM),
// 32-byte SHA-256, uint32 crc32, uint32 size, uint16 titleLen, title. Little-endian.

void Put(std::vector<uint8_t> &b, uint64_t v, int bytes)
{
	for (int i = 0; i < bytes; i++)
		b.push_back((uint8_t)(v >> (8 * i)));
}

struct Reader
{
	const std::vector<uint8_t> &b;
	size_t pos;
	bool ok;
	explicit Reader(const std::vector<uint8_t> &data) : b(data), pos(0), ok(true) {}
	uint64_t Get(int bytes)
	{
		if (!ok || b.size() - pos < (size_t)bytes) { ok = false; return 0; }
		uint64_t v = 0;
		for (int i = 0; i < bytes; i++)
			v |= (uint64_t)b[pos + i] << (8 * i);
		pos += bytes;
		return v;
	}
	bool Bytes(void *dst, size_t len)
	{
		if (!ok || b.size() - pos < len) { ok = false; return false; }
		memcpy(dst, &b[pos], len);
		pos += len;
		return true;
	}
	std::string Str(size_t len)
	{
		if (!ok || b.size() - pos < len) { ok = false; return std::string(); }
		std::string s(reinterpret_cast<const char *>(&b[pos]), len);
		pos += len;
		return s;
	}
};

void ReadCache(const std::string &path, std::map<std::string, Cached> &out)
{
	std::vector<uint8_t> data;
	if (path.empty() || !FK_ReadFile(path, data, 64u * 1024u * 1024u) || data.size() < 16 ||
		memcmp(&data[0], kCacheMagic, 8))
		return;
	Reader r(data);
	r.pos = 8;
	if ((uint32_t)r.Get(4) != FK_RomDbRevision())
		return; // titles may have changed with the database
	const uint32_t count = (uint32_t)r.Get(4);
	for (uint32_t i = 0; r.ok && i < count && i < kMaxEntries; i++)
	{
		Cached c;
		const uint16_t pathLen = (uint16_t)r.Get(2);
		c.entry.path = r.Str(pathLen);
		c.fileSize = r.Get(8);
		c.mtime = (int64_t)r.Get(8);
		const uint8_t flags = (uint8_t)r.Get(1);
		r.Bytes(c.entry.sha256, 32);
		c.entry.crc32 = (uint32_t)r.Get(4);
		c.entry.size = (uint32_t)r.Get(4);
		const uint16_t titleLen = (uint16_t)r.Get(2);
		c.entry.title = r.Str(titleLen);
		if (!r.ok || c.entry.path.empty() || memchr(c.entry.path.data(), 0, c.entry.path.size()))
			break;
		c.entry.fds = (flags & 1) != 0;
		c.notRom = (flags & 2) != 0;
		out[c.entry.path] = c;
	}
}

bool WriteCache(const std::string &path, const std::map<std::string, Cached> &entries)
{
	if (path.empty())
		return false;
	std::vector<uint8_t> b(kCacheMagic, kCacheMagic + 8);
	Put(b, FK_RomDbRevision(), 4);
	Put(b, entries.size(), 4);
	for (std::map<std::string, Cached>::const_iterator it = entries.begin(); it != entries.end(); ++it)
	{
		const Cached &c = it->second;
		const std::string &p = c.entry.path;
		const std::string t = c.entry.title.substr(0, 1024);
		Put(b, p.size(), 2);
		b.insert(b.end(), p.begin(), p.end());
		Put(b, c.fileSize, 8);
		Put(b, (uint64_t)c.mtime, 8);
		Put(b, (c.entry.fds ? 1 : 0) | (c.notRom ? 2 : 0), 1);
		b.insert(b.end(), c.entry.sha256, c.entry.sha256 + 32);
		Put(b, c.entry.crc32, 4);
		Put(b, c.entry.size, 4);
		Put(b, t.size(), 2);
		b.insert(b.end(), t.begin(), t.end());
	}
	return FK_WriteFileAtomic(path, &b[0], b.size());
}
}
bool FK_RomHashImage(const uint8_t *data, size_t size, FK_RomEntry *out)
{
	if (!data || !out || !LooksLikeRom(data, size) || size > FK_ROM_SIZE_LIMIT)
		return false;
	out->fds = !memcmp(data, "FDS\x1a", 4) || (size >= 15 && !memcmp(data + 1, "*NINTENDO-HVC*", 14));
	if (size >= 16 && !memcmp(data, "FDS\x1a", 4))
	{
		data += 16; // fwNES header; No-Intro FDS images are headerless
		size -= 16;
	}
	FK_Sha256(data, size, out->sha256);
	out->crc32 = FK_Crc32(0, data, size);
	out->size = (uint32_t)size;
	return true;
}

std::string FK_RomTitle(const uint8_t sha256[32], uint32_t crc32, uint32_t size, const std::string &path)
{
	const char *name = FK_RomDbLookup(sha256);
	if (!name)
		name = FK_RomDbLookupCrc(crc32, size);
	if (name)
		return name;
	// Drop an "archive|" prefix and the extension.
	std::string file = path.substr(path.find_last_of('|') == std::string::npos ? 0 : path.find_last_of('|') + 1);
	char suffix[16];
	snprintf(suffix, sizeof(suffix), " [%08X]", crc32);
	return FK_PathStem(file) + suffix;
}

bool FK_RomReadFile(const std::string &path, std::vector<uint8_t> &bytes)
{
	bytes.clear();
	if (FK_PathExtensionLower(path) == ".zip")
	{
		std::vector<uint8_t> zip;
		return FK_ReadFile(path, zip, kMaxZipFile) && ReadSingleRomZip(zip, bytes) && LooksLikeRom(&bytes[0], bytes.size());
	}
	if (!FK_ReadFile(path, bytes, FK_ROM_SIZE_LIMIT) || !LooksLikeRom(bytes.empty() ? NULL : &bytes[0], bytes.size()))
	{
		bytes.clear();
		return false;
	}
	return true;
}

void FK_RomCatalogSetFolder(const std::string &folder)
{
	// Build the lazily initialized tables here, on the thread that configures the catalog, so a
	// background scan never races their first use (XP toolsets may lack thread-safe statics).
	FK_RomDbRevision();
	FK_Crc32(0, "", 0);
	std::lock_guard<std::mutex> lock(catalogMutex);
	romFolder = folder;
}

std::string FK_RomCatalogGetFolder(void)
{
	std::lock_guard<std::mutex> lock(catalogMutex);
	return romFolder;
}

void FK_RomCatalogSetCacheFile(const std::string &path)
{
	std::lock_guard<std::mutex> lock(catalogMutex);
	cacheFile = path;
}
size_t FK_RomCatalogScan(const volatile bool *cancel)
{
	std::lock_guard<std::mutex> scanLock(scanMutex);
	std::string folder, cachePath;
	std::map<std::string, Cached> previous;
	{
		std::lock_guard<std::mutex> lock(catalogMutex);
		folder = romFolder;
		cachePath = cacheFile;
		previous = scanned;
	}
	if (previous.empty())
		ReadCache(cachePath, previous);

	std::map<std::string, Cached> current;
	bool changed = false;
	std::vector<std::pair<std::string, int> > folders;
	if (!folder.empty())
		folders.push_back(std::make_pair(folder, 0));
	std::vector<FK_DirEntry> items;
	std::vector<uint8_t> bytes;
	while (!folders.empty() && current.size() < kMaxEntries)
	{
		if (cancel && *cancel)
			return FK_RomCatalogList().size();
		const std::string dir = folders.back().first;
		const int depth = folders.back().second;
		folders.pop_back();
		if (!FK_ListDirectory(dir, items))
			continue;
		for (size_t i = 0; i < items.size() && current.size() < kMaxEntries; i++)
		{
			const FK_DirEntry &item = items[i];
			const std::string path = FK_PathJoin(dir, item.name);
			if (item.isLink || path.size() > 4096)
				continue;
			if (item.isDir)
			{
				if (depth < kMaxDepth)
					folders.push_back(std::make_pair(path, depth + 1));
				continue;
			}
			const std::string ext = FK_PathExtensionLower(item.name);
			if (!IsRomExtension(ext) && ext != ".zip")
				continue;
			std::map<std::string, Cached>::const_iterator old = previous.find(path);
			if (old != previous.end() && old->second.fileSize == item.size && old->second.mtime == item.mtime)
			{
				current[path] = old->second;
				continue;
			}
			if (cancel && *cancel)
				return FK_RomCatalogList().size();
			Cached c;
			c.fileSize = item.size;
			c.mtime = item.mtime;
			c.notRom = !FK_RomReadFile(path, bytes) || !FK_RomHashImage(&bytes[0], bytes.size(), &c.entry);
			c.entry.path = path;
			if (!c.notRom)
				c.entry.title = FK_RomTitle(c.entry.sha256, c.entry.crc32, c.entry.size, path);
			current[path] = c;
			changed = true;
		}
	}
	if (cancel && *cancel)
		return FK_RomCatalogList().size();
	if (changed || current.size() != previous.size())
		WriteCache(cachePath, current);
	{
		std::lock_guard<std::mutex> lock(catalogMutex);
		scanned.swap(current);
	}
	return FK_RomCatalogList().size();
}

static bool TitleLess(const FK_RomEntry &a, const FK_RomEntry &b)
{
	return a.title != b.title ? a.title < b.title : a.path < b.path;
}

std::vector<FK_RomEntry> FK_RomCatalogList(void)
{
	std::vector<FK_RomEntry> list;
	{
		std::lock_guard<std::mutex> lock(catalogMutex);
		for (std::map<std::string, Cached>::const_iterator it = scanned.begin(); it != scanned.end(); ++it)
		{
			if (!it->second.notRom)
				list.push_back(it->second.entry);
		}
		list.insert(list.end(), sessionEntries.begin(), sessionEntries.end());
	}
	std::sort(list.begin(), list.end(), TitleLess);
	return list;
}

bool FK_RomCatalogFind(const uint8_t sha256[32], FK_RomEntry *out)
{
	std::lock_guard<std::mutex> lock(catalogMutex);
	for (size_t i = 0; i < sessionEntries.size(); i++)
	{
		if (!memcmp(sessionEntries[i].sha256, sha256, 32))
		{
			if (out) *out = sessionEntries[i];
			return true;
		}
	}
	for (std::map<std::string, Cached>::const_iterator it = scanned.begin(); it != scanned.end(); ++it)
	{
		if (!it->second.notRom && !memcmp(it->second.entry.sha256, sha256, 32))
		{
			if (out) *out = it->second.entry;
			return true;
		}
	}
	return false;
}
// ---- loaded game -----------------------------------------------------------------------------
// Only touched on the emulation thread.
static bool loadedCached = false;
static FK_LoadedRom loadedRom;

extern char LoadedRomFNamePatchToUse[4096];

static bool ReadLoadedBytes(std::string &path, std::vector<uint8_t> &bytes)
{
	bytes.clear();
	if (!GameInfo || !GameInfo->filename || GameInfo->loadedFromTmpFile)
		return false;
	path.clear();
	if (GameInfo->archiveFilename)
	{
		path = GameInfo->archiveFilename;
		path += "|";
	}
	path += GameInfo->filename;
	const char *extensions[] = { "nes", "fds", "nsf", "unf", "unif", 0 };
	int userCancel = 0;
	FCEUFILE *fp = FCEU_fopen(path.c_str(), LoadedRomFNamePatchToUse[0] ? LoadedRomFNamePatchToUse : NULL,
		"rb", 0, -1, extensions, &userCancel);
	if (!fp)
		return false;
	const size_t size = fp->stream->size();
	bool ok = size > 0 && size <= FK_ROM_SIZE_LIMIT;
	if (ok)
	{
		bytes.resize(size);
		fp->stream->fseek(0, SEEK_SET);
		ok = fp->stream->fread(&bytes[0], size) == size;
	}
	FCEU_fclose(fp);
	if (!ok)
		bytes.clear();
	return ok;
}

bool FK_RomGetLoaded(FK_LoadedRom *out, bool wantBytes)
{
	if (!GameInfo || GameInfo->type == GIT_NSF)
		return false;
	if (!loadedCached || (wantBytes && loadedRom.bytes.empty()))
	{
		FK_LoadedRom fresh;
		std::string path;
		if (!ReadLoadedBytes(path, fresh.bytes) || !FK_RomHashImage(&fresh.bytes[0], fresh.bytes.size(), &fresh.entry))
			return false;
		fresh.entry.path = path;
		fresh.entry.title = FK_RomTitle(fresh.entry.sha256, fresh.entry.crc32, fresh.entry.size, path);
		fresh.entry.sessionOnly = true;
		fresh.valid = true;
		loadedRom = fresh;
		loadedCached = true;
	}
	if (out)
	{
		out->valid = loadedRom.valid;
		out->entry = loadedRom.entry;
		if (wantBytes)
			out->bytes = loadedRom.bytes;
		else
			out->bytes.clear();
	}
	if (!wantBytes)
		std::vector<uint8_t>().swap(loadedRom.bytes); // keep memory low between transfers
	return loadedRom.valid;
}

bool FK_RomCatalogAddLoaded(void)
{
	FK_LoadedRom rom;
	if (!FK_RomGetLoaded(&rom, false))
		return false;
	if (FK_RomCatalogFind(rom.entry.sha256, NULL))
		return true;
	std::lock_guard<std::mutex> lock(catalogMutex);
	sessionEntries.push_back(rom.entry);
	return true;
}

void FK_RomCatalogOnGameChanged(void)
{
	loadedCached = false;
	loadedRom = FK_LoadedRom();
}
