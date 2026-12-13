// FCEUXK - No-Intro ROM name database compiled into the executable.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).

#include "romdb.h"
#include "sha256.h"

#include <string.h>

namespace
{
uint32_t ReadLe32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Validated view of the blob. Every offset is checked once here, so lookups can trust it.
struct RomDb
{
	const uint8_t *data;
	size_t size;
	const uint8_t *records;    // count * 36
	uint32_t count;
	const uint8_t *fallback;   // fallbackCount * 12
	uint32_t fallbackCount;
	std::string version;
	uint32_t revision;

	RomDb() : data(NULL), size(0), records(NULL), count(0), fallback(NULL), fallbackCount(0), revision(0)
	{
		size_t blobSize = 0;
		const uint8_t *blob = FK_RomDbBlob(&blobSize);
		if (blob && blobSize >= 16 && Parse(blob, blobSize))
		{
			data = blob;
			size = blobSize;
			revision = FK_Crc32(0, blob, blobSize);
		}
		else
		{
			records = fallback = NULL;
			count = fallbackCount = 0;
			version.clear();
		}
	}

	bool ValidName(uint32_t offset, size_t nameStart, const uint8_t *blob, size_t blobSize) const
	{
		return offset >= nameStart && offset < blobSize && memchr(blob + offset, 0, blobSize - offset) != NULL;
	}

	bool Parse(const uint8_t *blob, size_t blobSize)
	{
		if (memcmp(blob, "FKROMDB1", 8) != 0)
			return false;
		const uint32_t textSize = ReadLe32(blob + 8);
		if (textSize > blobSize - 16)
			return false;
		version.assign(reinterpret_cast<const char *>(blob + 12), textSize);
		size_t pos = 12 + (size_t)textSize;
		const uint32_t n = ReadLe32(blob + pos);
		pos += 4;
		if (n > (blobSize - pos) / 36)
			return false;
		const uint8_t *rec = blob + pos;
		pos += (size_t)n * 36;
		if (blobSize - pos < 4)
			return false;
		const uint32_t m = ReadLe32(blob + pos);
		pos += 4;
		if (m > (blobSize - pos) / 12)
			return false;
		const uint8_t *fb = blob + pos;
		pos += (size_t)m * 12;
		const size_t nameStart = pos;
		for (uint32_t i = 0; i < n; i++)
		{
			if (!ValidName(ReadLe32(rec + i * 36 + 32), nameStart, blob, blobSize))
				return false;
			if (i && memcmp(rec + (i - 1) * 36, rec + i * 36, 32) >= 0)
				return false; // must be strictly sorted for binary search
		}
		for (uint32_t i = 0; i < m; i++)
		{
			if (!ValidName(ReadLe32(fb + i * 12 + 8), nameStart, blob, blobSize))
				return false;
		}
		records = rec;
		count = n;
		fallback = fb;
		fallbackCount = m;
		return true;
	}
};

const RomDb &Db()
{
	static const RomDb db;
	return db;
}
}

const char *FK_RomDbLookup(const uint8_t sha256[32])
{
	const RomDb &db = Db();
	uint32_t first = 0, last = db.count;
	while (first < last)
	{
		const uint32_t middle = first + (last - first) / 2;
		const uint8_t *record = db.records + (size_t)middle * 36;
		const int cmp = memcmp(sha256, record, 32);
		if (cmp > 0)
			first = middle + 1;
		else if (cmp < 0)
			last = middle;
		else
			return reinterpret_cast<const char *>(db.data + ReadLe32(record + 32));
	}
	return NULL;
}

const char *FK_RomDbLookupCrc(uint32_t crc32, uint32_t size)
{
	const RomDb &db = Db();
	const uint64_t key = ((uint64_t)crc32 << 32) | size;
	uint32_t first = 0, last = db.fallbackCount;
	while (first < last)
	{
		const uint32_t middle = first + (last - first) / 2;
		const uint8_t *record = db.fallback + (size_t)middle * 12;
		const uint64_t value = ((uint64_t)ReadLe32(record) << 32) | ReadLe32(record + 4);
		if (key > value)
			first = middle + 1;
		else if (key < value)
			last = middle;
		else
			return reinterpret_cast<const char *>(db.data + ReadLe32(record + 8));
	}
	return NULL;
}

uint32_t FK_RomDbCount(void)
{
	return Db().count;
}

uint32_t FK_RomDbFallbackCount(void)
{
	return Db().fallbackCount;
}

std::string FK_RomDbVersion(void)
{
	return Db().version;
}

uint32_t FK_RomDbRevision(void)
{
	return Db().revision;
}
