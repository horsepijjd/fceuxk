// FCEUXK - small portable file helpers. Paths are UTF-8 on every platform.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).

#include "fsutil.h"

#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef _WIN32
static std::wstring Wide(const std::string &s)
{
	if (s.empty())
		return std::wstring();
	int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), NULL, 0);
	if (n <= 0)
		return std::wstring();
	std::wstring w(n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
	return w;
}

static std::string Narrow(const wchar_t *w)
{
	int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
	if (n <= 1)
		return std::string();
	std::string s(n - 1, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, NULL, NULL);
	return s;
}
#endif

FILE *FK_FileOpen(const std::string &path, const char *mode)
{
#ifdef _WIN32
	return _wfopen(Wide(path).c_str(), Wide(mode).c_str());
#else
	return fopen(path.c_str(), mode);
#endif
}

bool FK_FileStat(const std::string &path, uint64_t *size, int64_t *mtime)
{
#ifdef _WIN32
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (!GetFileAttributesExW(Wide(path).c_str(), GetFileExInfoStandard, &data) ||
		(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
		return false;
	if (size) *size = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
	if (mtime) *mtime = (int64_t)(((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32) | data.ftLastWriteTime.dwLowDateTime);
	return true;
#else
	struct stat st;
	if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
		return false;
	if (size) *size = (uint64_t)st.st_size;
	if (mtime) *mtime = (int64_t)st.st_mtime;
	return true;
#endif
}

bool FK_FileExists(const std::string &path)
{
	return FK_FileStat(path, NULL, NULL);
}
bool FK_ReadFile(const std::string &path, std::vector<uint8_t> &out, size_t limit)
{
	out.clear();
	FILE *f = FK_FileOpen(path, "rb");
	if (!f)
		return false;
	bool ok = false;
	if (fseek(f, 0, SEEK_END) == 0)
	{
		long size = ftell(f);
		if (size >= 0 && (unsigned long)size <= limit && fseek(f, 0, SEEK_SET) == 0)
		{
			out.resize((size_t)size);
			ok = size == 0 || fread(&out[0], 1, out.size(), f) == out.size();
		}
	}
	fclose(f);
	if (!ok)
		out.clear();
	return ok;
}

bool FK_WriteFileAtomic(const std::string &path, const void *data, size_t size)
{
	const std::string temp = path + ".tmp";
	FILE *f = FK_FileOpen(temp, "wb");
	if (!f)
		return false;
	bool ok = size == 0 || fwrite(data, 1, size, f) == size;
	ok = fclose(f) == 0 && ok;
	if (ok)
	{
#ifdef _WIN32
		ok = MoveFileExW(Wide(temp).c_str(), Wide(path).c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
		ok = rename(temp.c_str(), path.c_str()) == 0;
#endif
	}
	if (!ok)
	{
#ifdef _WIN32
		DeleteFileW(Wide(temp).c_str());
#else
		unlink(temp.c_str());
#endif
	}
	return ok;
}
bool FK_ListDirectory(const std::string &dir, std::vector<FK_DirEntry> &out)
{
	out.clear();
#ifdef _WIN32
	WIN32_FIND_DATAW item;
	HANDLE search = FindFirstFileW(Wide(FK_PathJoin(dir, "*")).c_str(), &item);
	if (search == INVALID_HANDLE_VALUE)
		return false;
	do
	{
		if (!wcscmp(item.cFileName, L".") || !wcscmp(item.cFileName, L".."))
			continue;
		FK_DirEntry e;
		e.name = Narrow(item.cFileName);
		e.isDir = (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		e.isLink = (item.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
		e.size = ((uint64_t)item.nFileSizeHigh << 32) | item.nFileSizeLow;
		e.mtime = (int64_t)(((uint64_t)item.ftLastWriteTime.dwHighDateTime << 32) | item.ftLastWriteTime.dwLowDateTime);
		if (!e.name.empty())
			out.push_back(e);
	} while (FindNextFileW(search, &item));
	FindClose(search);
	return true;
#else
	DIR *d = opendir(dir.c_str());
	if (!d)
		return false;
	while (struct dirent *ent = readdir(d))
	{
		if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
			continue;
		FK_DirEntry e;
		e.name = ent->d_name;
		const std::string full = FK_PathJoin(dir, e.name);
		struct stat lst, st;
		if (lstat(full.c_str(), &lst) != 0)
			continue;
		e.isLink = S_ISLNK(lst.st_mode);
		if (stat(full.c_str(), &st) != 0)
			continue;
		e.isDir = S_ISDIR(st.st_mode);
		if (!e.isDir && !S_ISREG(st.st_mode))
			continue;
		e.size = (uint64_t)st.st_size;
		e.mtime = (int64_t)st.st_mtime;
		out.push_back(e);
	}
	closedir(d);
	return true;
#endif
}

bool FK_MakeDirectory(const std::string &dir)
{
#ifdef _WIN32
	return _wmkdir(Wide(dir).c_str()) == 0;
#else
	return mkdir(dir.c_str(), 0777) == 0;
#endif
}

bool FK_DeleteFile(const std::string &path)
{
#ifdef _WIN32
	return DeleteFileW(Wide(path).c_str()) != 0;
#else
	return unlink(path.c_str()) == 0;
#endif
}

static bool IsSeparator(char c)
{
#ifdef _WIN32
	return c == '/' || c == '\\';
#else
	return c == '/';
#endif
}
std::string FK_PathJoin(const std::string &dir, const std::string &name)
{
	if (dir.empty())
		return name;
	if (IsSeparator(dir[dir.size() - 1]))
		return dir + name;
#ifdef _WIN32
	return dir + "\\" + name;
#else
	return dir + "/" + name;
#endif
}

static size_t LastSeparator(const std::string &path)
{
	for (size_t i = path.size(); i > 0; i--)
	{
		if (IsSeparator(path[i - 1]))
			return i - 1;
	}
	return std::string::npos;
}

std::string FK_PathDirectory(const std::string &path)
{
	size_t sep = LastSeparator(path);
	return sep == std::string::npos ? std::string() : path.substr(0, sep);
}

std::string FK_PathFileName(const std::string &path)
{
	size_t sep = LastSeparator(path);
	return sep == std::string::npos ? path : path.substr(sep + 1);
}

std::string FK_PathStem(const std::string &path)
{
	std::string name = FK_PathFileName(path);
	size_t dot = name.find_last_of('.');
	return dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
}

std::string FK_PathExtensionLower(const std::string &path)
{
	std::string name = FK_PathFileName(path);
	size_t dot = name.find_last_of('.');
	if (dot == std::string::npos || dot == 0)
		return std::string();
	std::string ext = name.substr(dot);
	for (size_t i = 0; i < ext.size(); i++)
	{
		if (ext[i] >= 'A' && ext[i] <= 'Z')
			ext[i] = (char)(ext[i] - 'A' + 'a');
	}
	return ext;
}

std::string FK_SanitizeFileName(const std::string &name)
{
	std::string out;
	for (size_t i = 0; i < name.size(); i++)
	{
		unsigned char c = (unsigned char)name[i];
		if (c < 0x20 || strchr("<>:\"/\\|?*", c))
			out += '_';
		else
			out += (char)c;
	}
	// Windows rejects names that end with a dot or a space.
	while (!out.empty() && (out[out.size() - 1] == '.' || out[out.size() - 1] == ' '))
		out.erase(out.size() - 1);
	if (out.size() > 150)
	{
		size_t cut = 150;
		while (cut && ((unsigned char)out[cut] & 0xC0) == 0x80)
			cut--; // do not split a UTF-8 sequence
		out.resize(cut);
	}
	return out.empty() ? std::string("game") : out;
}
