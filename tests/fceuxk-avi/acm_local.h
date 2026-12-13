// FCEUXK AVI tests: installs an ACM driver (.acm file) for this process only.
//
// acmDriverAdd(ACM_DRIVERADDF_FUNCTION) registers the module's DriverProc as a
// local driver, so codecs that are not installed system-wide (for example
// AC3ACM, which needs an administrator to install) can be tested without
// changing the system. Set FK_AVI_ACM_DRIVERS to a ';'-separated list of
// .acm paths; drivers that do not match the process architecture fail to
// load and are reported.

#ifndef FK_ACM_LOCAL_H
#define FK_ACM_LOCAL_H

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmreg.h>
#include <msacm.h>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace acmlocal
{
inline bool add_driver(const std::string &path)
{
	HMODULE module = LoadLibraryA(path.c_str());
	if (!module)
	{
		std::printf("local ACM driver %s: LoadLibrary failed (%lu)\n", path.c_str(), GetLastError());
		return false;
	}
	FARPROC proc = GetProcAddress(module, "DriverProc");
	HACMDRIVERID id = nullptr;
	const MMRESULT r = proc ? acmDriverAdd(&id, module, LPARAM(proc), 0, ACM_DRIVERADDF_FUNCTION | ACM_DRIVERADDF_LOCAL) :
	                   MMSYSERR_ERROR;
	std::printf("local ACM driver %s: %s\n", path.c_str(), r == MMSYSERR_NOERROR ? "added" : "acmDriverAdd failed");
	return r == MMSYSERR_NOERROR;
}

// Adds every driver listed in FK_AVI_ACM_DRIVERS. Returns the number added.
inline unsigned add_from_environment()
{
	const char *list = std::getenv("FK_AVI_ACM_DRIVERS");
	unsigned added = 0;
	std::string all = list ? list : "";
	std::string::size_type start = 0;
	while (start < all.size())
	{
		std::string::size_type end = all.find(';', start);
		if (end == std::string::npos)
			end = all.size();
		if (end > start)
			added += add_driver(all.substr(start, end - start));
		start = end + 1;
	}
	return added;
}
}

#endif
