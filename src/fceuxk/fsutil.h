// FCEUXK - small portable file helpers. Paths are UTF-8 on every platform.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).

#ifndef FCEUXK_FSUTIL_H
#define FCEUXK_FSUTIL_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>

struct FK_DirEntry
{
	std::string name;   // file name only
	bool isDir;
	bool isLink;        // symlink / reparse point (not followed by recursive scans)
	uint64_t size;
	int64_t mtime;      // platform units; only compared for equality
};

FILE *FK_FileOpen(const std::string &path, const char *mode);
bool FK_FileExists(const std::string &path);
bool FK_FileStat(const std::string &path, uint64_t *size, int64_t *mtime);
// Reads a whole file. Fails if it is larger than limit bytes.
bool FK_ReadFile(const std::string &path, std::vector<uint8_t> &out, size_t limit);
// Writes to "<path>.tmp" and renames it over path.
bool FK_WriteFileAtomic(const std::string &path, const void *data, size_t size);
bool FK_ListDirectory(const std::string &dir, std::vector<FK_DirEntry> &out);
bool FK_MakeDirectory(const std::string &dir);
bool FK_DeleteFile(const std::string &path);

std::string FK_PathJoin(const std::string &dir, const std::string &name);
std::string FK_PathDirectory(const std::string &path);   // without trailing separator
std::string FK_PathFileName(const std::string &path);    // "a/b/c.nes" -> "c.nes"
std::string FK_PathStem(const std::string &path);        // "a/b/c.nes" -> "c"
std::string FK_PathExtensionLower(const std::string &path); // "a/b/C.NES" -> ".nes"

// Replaces characters that are invalid in file names on any supported OS.
std::string FK_SanitizeFileName(const std::string &name);

#endif
