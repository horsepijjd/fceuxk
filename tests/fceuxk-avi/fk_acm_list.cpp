// FCEUXK ACM codec inventory.
//
// Lists every installed ACM driver, its format tags and, for each FCEUX sound
// rate, the formats that ACM reports it can produce from 16-bit mono PCM
// (ACM_FORMATENUMF_CONVERT), plus every format of the tag regardless of the
// source (to show codecs that only take stereo or specific rates). For each
// format it tries acmStreamOpen from mono PCM at the rate, from stereo PCM and
// from PCM at the format's own rate, and prints acmFormatSuggest's answer.
//
// Usage: fk_acm_list.exe [rate ...]   (default 11025 22050 44100 48000 96000)

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmreg.h>
#include <msacm.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "acm_local.h"
#pragma comment(lib, "msacm32.lib")
#pragma comment(lib, "winmm.lib")

namespace
{
DWORD max_format = 0;

WAVEFORMATEX pcm_format(DWORD rate, WORD channels)
{
	WAVEFORMATEX pcm = {};
	pcm.wFormatTag = WAVE_FORMAT_PCM;
	pcm.nChannels = channels;
	pcm.nSamplesPerSec = rate;
	pcm.wBitsPerSample = 16;
	pcm.nBlockAlign = WORD(2 * channels);
	pcm.nAvgBytesPerSec = rate * pcm.nBlockAlign;
	return pcm;
}

bool can_open(const WAVEFORMATEX &source, const WAVEFORMATEX *destination)
{
	WAVEFORMATEX src = source;
	HACMSTREAM stream = nullptr;
	const MMRESULT r = acmStreamOpen(&stream, nullptr, &src, const_cast<WAVEFORMATEX *>(destination), nullptr, 0, 0,
	                                 ACM_STREAMOPENF_NONREALTIME);
	if (r == MMSYSERR_NOERROR)
		acmStreamClose(stream, 0);
	return r == MMSYSERR_NOERROR;
}

std::string hex_extra(const WAVEFORMATEX *wfx)
{
	std::string s;
	const BYTE *extra = reinterpret_cast<const BYTE *>(wfx) + sizeof(WAVEFORMATEX);
	char b[4];
	for (WORD i = 0; i < wfx->cbSize && i < 32; ++i)
	{
		std::snprintf(b, sizeof(b), "%02x", extra[i]);
		s += b;
	}
	return s;
}

struct DriverInfo
{
	std::string name;
	std::string longName;
	DWORD support;
	std::vector<std::pair<DWORD, std::string>> tags;
};

BOOL CALLBACK tag_callback(HACMDRIVERID, LPACMFORMATTAGDETAILS details, DWORD_PTR instance, DWORD)
{
	DriverInfo &info = *reinterpret_cast<DriverInfo *>(instance);
	info.tags.push_back(std::make_pair(details->dwFormatTag, std::string(details->szFormatTag)));
	return TRUE;
}

struct FormatList
{
	std::vector<std::vector<BYTE>> formats;
	std::vector<std::string> names;
};

BOOL CALLBACK format_callback(HACMDRIVERID, LPACMFORMATDETAILS details, DWORD_PTR instance, DWORD)
{
	FormatList &list = *reinterpret_cast<FormatList *>(instance);
	const BYTE *raw = reinterpret_cast<const BYTE *>(details->pwfx);
	const std::size_t size = sizeof(WAVEFORMATEX) + (details->pwfx->wFormatTag == WAVE_FORMAT_PCM ? 0 : details->pwfx->cbSize);
	list.formats.push_back(std::vector<BYTE>(raw, raw + size));
	list.names.push_back(details->szFormat);
	return TRUE;
}

void list_formats(HACMDRIVER driver, DWORD tag, const WAVEFORMATEX *source, DWORD flags, FormatList &list)
{
	std::vector<BYTE> buffer(max_format);
	WAVEFORMATEX *wfx = reinterpret_cast<WAVEFORMATEX *>(buffer.data());
	if (source)
		std::memcpy(wfx, source, sizeof(WAVEFORMATEX));
	else
		wfx->wFormatTag = WORD(tag);
	if (!source)
		flags |= ACM_FORMATENUMF_WFORMATTAG;
	ACMFORMATDETAILS details = {};
	details.cbStruct = sizeof(details);
	details.dwFormatTag = tag;
	details.pwfx = wfx;
	details.cbwfx = max_format;
	acmFormatEnum(driver, &details, format_callback, DWORD_PTR(&list), flags);
}

std::vector<DriverInfo> *drivers_out = nullptr;
std::vector<HACMDRIVERID> *ids_out = nullptr;

BOOL CALLBACK driver_callback(HACMDRIVERID id, DWORD_PTR, DWORD support)
{
	ACMDRIVERDETAILS details = {};
	details.cbStruct = sizeof(details);
	if (acmDriverDetails(id, &details, 0) != MMSYSERR_NOERROR)
		return TRUE;
	DriverInfo info;
	info.name = details.szShortName;
	info.longName = details.szLongName;
	info.support = support;
	HACMDRIVER driver = nullptr;
	if (acmDriverOpen(&driver, id, 0) == MMSYSERR_NOERROR)
	{
		std::vector<BYTE> buffer(max_format);
		ACMFORMATTAGDETAILS tag = {};
		tag.cbStruct = sizeof(tag);
		acmFormatTagEnum(driver, &tag, tag_callback, DWORD_PTR(&info), 0);
		acmDriverClose(driver, 0);
	}
	drivers_out->push_back(info);
	ids_out->push_back(id);
	return TRUE;
}
}

int main(int argc, char **argv)
{
	std::vector<DWORD> rates;
	for (int i = 1; i < argc; ++i)
		rates.push_back(DWORD(std::strtoul(argv[i], nullptr, 10)));
	if (rates.empty())
		rates = {11025, 22050, 44100, 48000, 96000};
	if (acmMetrics(nullptr, ACM_METRIC_MAX_SIZE_FORMAT, &max_format) != MMSYSERR_NOERROR || max_format < sizeof(WAVEFORMATEX))
	{
		std::printf("no ACM\n");
		return 1;
	}
	std::printf("ACM inventory, %s process, max format size %lu\n", sizeof(void *) == 8 ? "64-bit" : "32-bit",
	            max_format);
	if (acmlocal::add_from_environment())
		acmMetrics(nullptr, ACM_METRIC_MAX_SIZE_FORMAT, &max_format);
	std::vector<DriverInfo> drivers;
	std::vector<HACMDRIVERID> ids;
	drivers_out = &drivers;
	ids_out = &ids;
	acmDriverEnum(driver_callback, 0, ACM_DRIVERENUMF_DISABLED);
	for (std::size_t d = 0; d < drivers.size(); ++d)
	{
		const DriverInfo &info = drivers[d];
		std::printf("\nDRIVER %s (%s) support 0x%08lx%s\n", info.name.c_str(), info.longName.c_str(), info.support,
		            info.support & ACMDRIVERDETAILS_SUPPORTF_DISABLED ? " DISABLED" : "");
		HACMDRIVER driver = nullptr;
		if (acmDriverOpen(&driver, ids[d], 0) != MMSYSERR_NOERROR)
		{
			std::printf("  (cannot open)\n");
			continue;
		}
		for (std::size_t t = 0; t < info.tags.size(); ++t)
		{
			const DWORD tag = info.tags[t].first;
			std::printf("  TAG 0x%04lx %s\n", tag, info.tags[t].second.c_str());
			if (tag == WAVE_FORMAT_PCM)
				continue;
			// All formats of the tag, with which sources open a stream.
			FormatList all;
			list_formats(driver, tag, nullptr, 0, all);
			std::set<std::string> lines;
			for (std::size_t f = 0; f < all.formats.size(); ++f)
			{
				const WAVEFORMATEX *wfx = reinterpret_cast<const WAVEFORMATEX *>(all.formats[f].data());
				const bool mono = can_open(pcm_format(wfx->nSamplesPerSec, 1), wfx);
				const bool stereo = can_open(pcm_format(wfx->nSamplesPerSec, 2), wfx);
				char line[512];
				std::snprintf(line, sizeof(line),
				              "    fmt %6lu Hz %u ch %2u bit align %4u avg %6lu cb %2u [%s] enc-from-pcm16: mono %s stereo %s  %s",
				              wfx->nSamplesPerSec, wfx->nChannels, wfx->wBitsPerSample, wfx->nBlockAlign,
				              wfx->nAvgBytesPerSec, wfx->cbSize, hex_extra(wfx).c_str(), mono ? "Y" : "n",
				              stereo ? "Y" : "n", all.names[f].c_str());
				std::printf("%s\n", line);
			}
			// Per FCEUX rate: what CONVERT enumeration offers for mono and what acmFormatSuggest returns.
			for (std::size_t r = 0; r < rates.size(); ++r)
			{
				const WAVEFORMATEX mono = pcm_format(rates[r], 1);
				FormatList conv;
				list_formats(driver, tag, &mono, ACM_FORMATENUMF_CONVERT, conv);
				unsigned openable = 0, listed = 0;
				for (std::size_t f = 0; f < conv.formats.size(); ++f)
				{
					const WAVEFORMATEX *c = reinterpret_cast<const WAVEFORMATEX *>(conv.formats[f].data());
					if (c->wFormatTag != tag)
						continue;
					++listed;
					const bool ok = can_open(mono, c);
					openable += ok;
					std::printf("      convert %6lu Hz %u ch align %4u avg %6lu cb %2u [%s] opens %s  %s\n",
					            c->nSamplesPerSec, c->nChannels, c->nBlockAlign, c->nAvgBytesPerSec, c->cbSize,
					            hex_extra(c).c_str(), ok ? "Y" : "n", conv.names[f].c_str());
				}
				conv.formats.resize(listed);
				std::vector<BYTE> buffer(max_format);
				WAVEFORMATEX *suggest = reinterpret_cast<WAVEFORMATEX *>(buffer.data());
				suggest->wFormatTag = WORD(tag);
				WAVEFORMATEX src = mono;
				const MMRESULT s = acmFormatSuggest(driver, &src, suggest, max_format, ACM_FORMATSUGGESTF_WFORMATTAG);
				std::printf("    rate %5lu mono: CONVERT lists %u format(s), %u open; suggest ", rates[r],
				            unsigned(conv.formats.size()), openable);
				if (s == MMSYSERR_NOERROR)
					std::printf("%lu Hz %u ch align %u avg %lu cb %u [%s] (opens %s)\n", suggest->nSamplesPerSec,
					            suggest->nChannels, suggest->nBlockAlign, suggest->nAvgBytesPerSec, suggest->cbSize,
					            hex_extra(suggest).c_str(), can_open(mono, suggest) ? "Y" : "n");
				else
					std::printf("error %u\n", s);
			}
		}
		acmDriverClose(driver, 0);
	}

	// What the recorder's format selector offers: every driver's formats that
	// convert from mono 16-bit PCM at the rate, with the rate and channel count fixed.
	for (std::size_t r = 0; r < rates.size(); ++r)
	{
		const WAVEFORMATEX mono = pcm_format(rates[r], 1);
		FormatList conv;
		list_formats(nullptr, 0, &mono, ACM_FORMATENUMF_CONVERT | ACM_FORMATENUMF_NSAMPLESPERSEC | ACM_FORMATENUMF_NCHANNELS,
		             conv);
		std::map<WORD, unsigned> per_tag, open_tag;
		for (std::size_t f = 0; f < conv.formats.size(); ++f)
		{
			const WAVEFORMATEX *c = reinterpret_cast<const WAVEFORMATEX *>(conv.formats[f].data());
			++per_tag[c->wFormatTag];
			open_tag[c->wFormatTag] += can_open(mono, c);
		}
		std::printf("\nSELECTOR rate %lu mono:", rates[r]);
		for (std::map<WORD, unsigned>::const_iterator i = per_tag.begin(); i != per_tag.end(); ++i)
			std::printf(" 0x%04x=%u(%u open)", i->first, i->second, open_tag[i->first]);
		std::printf("\n");
	}
	return 0;
}
