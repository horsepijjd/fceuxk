// FCEUXK AVI structure checker.
//
// Usage: fk_avi_check.exe <file.avi> [...]
// Validates the RIFF/AVIX structure, idx1, OpenDML super and standard indexes
// and the stream headers of recordings (see avi_check.h) and prints a summary.
// Compressed audio is decoded back to PCM through ACM: it must decode, and the
// decoded length must match the stream header's duration. Drivers that are not
// installed system-wide can be loaded with FK_AVI_ACM_DRIVERS (acm_local.h).
// Exit code 0 when every file is valid.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmreg.h>
#include <msacm.h>

#include <cmath>
#include <cstdio>
#include <vector>

#include "acm_local.h"
#include "avi_check.h"

#pragma comment(lib, "msacm32.lib")

namespace
{
// Decodes the audio stream to 16-bit PCM with the stream's channel count. Returns the sample frames, -1 on failure.
long long decode(const char *path, const avicheck::Stream &stream)
{
	avicheck::Reader reader(path);
	std::vector<BYTE> input;
	for (std::size_t i = 0; i < stream.packets.size(); ++i)
	{
		const std::size_t at = input.size();
		input.resize(at + stream.packets[i].size);
		if (stream.packets[i].size && !reader.read(stream.packets[i].header + 8, &input[at], stream.packets[i].size))
			return -1;
	}
	std::vector<BYTE> format(stream.format);
	if (format.size() < sizeof(WAVEFORMATEX))
		return -1;
	WAVEFORMATEX *source = reinterpret_cast<WAVEFORMATEX *>(format.data());
	WAVEFORMATEX pcm = {};
	pcm.wFormatTag = WAVE_FORMAT_PCM;
	pcm.nChannels = source->nChannels;
	pcm.nSamplesPerSec = source->nSamplesPerSec;
	pcm.wBitsPerSample = 16;
	pcm.nBlockAlign = WORD(2 * pcm.nChannels);
	pcm.nAvgBytesPerSec = pcm.nSamplesPerSec * pcm.nBlockAlign;
	HACMSTREAM decoder = nullptr;
	if (acmStreamOpen(&decoder, nullptr, source, &pcm, nullptr, 0, 0, ACM_STREAMOPENF_NONREALTIME) != MMSYSERR_NOERROR)
		return -1;
	unsigned long long bytes = 0;
	DWORD offset = 0;
	bool ok = true;
	while (ok && offset < input.size())
	{
		const DWORD amount = DWORD(input.size() - offset);
		DWORD capacity = 0;
		if (acmStreamSize(decoder, amount, &capacity, ACM_STREAMSIZEF_SOURCE) != MMSYSERR_NOERROR || !capacity)
			capacity = amount * 16 + 65536;
		std::vector<BYTE> chunk(capacity + capacity / 4 + 65536);
		ACMSTREAMHEADER header = {};
		header.cbStruct = sizeof(header);
		header.pbSrc = &input[offset];
		header.cbSrcLength = amount;
		header.pbDst = chunk.data();
		header.cbDstLength = DWORD(chunk.size());
		ok = acmStreamPrepareHeader(decoder, &header, 0) == MMSYSERR_NOERROR;
		if (!ok)
			break;
		ok = acmStreamConvert(decoder, &header, (offset ? 0 : ACM_STREAMCONVERTF_START) | ACM_STREAMCONVERTF_END) ==
		     MMSYSERR_NOERROR;
		acmStreamUnprepareHeader(decoder, &header, 0);
		bytes += header.cbDstLengthUsed;
		if (!header.cbSrcLengthUsed)
			break;
		offset += header.cbSrcLengthUsed;
	}
	acmStreamClose(decoder, 0);
	return ok ? (long long)(bytes / pcm.nBlockAlign) : -1;
}
}

int main(int argc, char **argv)
{
	if (argc < 2)
	{
		std::printf("usage: fk_avi_check <file.avi> [...]\n");
		return 2;
	}
	acmlocal::add_from_environment();
	int bad = 0;
	for (int i = 1; i < argc; ++i)
	{
		const avicheck::Report r = avicheck::check(argv[i]);
		std::printf("%s: %llu bytes, %u RIFF(s), %s\n", argv[i], (unsigned long long)r.file_size,
		            unsigned(r.riffs.size()), r.opendml ? "OpenDML" : "AVI 1.0");
		bool decoded_ok = true;
		for (std::size_t s = 0; s < r.streams.size(); ++s)
		{
			const avicheck::Stream &st = r.streams[s];
			std::printf("  stream %u %s handler %s: %u packets, dwLength %u, dwStart %u, rate %u/%u, sample size %u",
			            unsigned(s), avicheck::fourcc(st.type).c_str(), avicheck::fourcc(st.handler).c_str(),
			            unsigned(st.packets.size()), st.length, st.start, st.rate, st.scale, st.sample_size);
			if (st.type == avicheck::tag("auds"))
				std::printf(", format 0x%04x %u Hz %u ch align %u", st.format_tag, st.samples_per_sec, st.channels,
				            st.block_align);
			std::printf("\n");
			if (st.type != avicheck::tag("auds") || !st.rate || !st.samples_per_sec ||
			    (st.format_tag == WAVE_FORMAT_PCM && st.bits == 16))
				continue;
			const double seconds = double(st.length) * st.scale / st.rate;
			const long long samples = decode(argv[i], st);
			if (samples < 0)
			{
				std::printf("  ERROR: the audio stream does not decode through ACM\n");
				decoded_ok = false;
				continue;
			}
			const double decoded_seconds = double(samples) / st.samples_per_sec;
			std::printf("  audio decodes to %lld samples (%.4f s), header duration %.4f s\n", samples, decoded_seconds,
			            seconds);
			// One codec frame (at most 1536 samples here) or 1% of byte-clock rounding.
			if (std::fabs(decoded_seconds - seconds) > 1536.0 / st.samples_per_sec + seconds * 0.01)
			{
				std::printf("  ERROR: the decoded length does not match the header\n");
				decoded_ok = false;
			}
		}
		for (std::size_t e = 0; e < r.errors.size(); ++e)
			std::printf("  ERROR: %s\n", r.errors[e].c_str());
		std::printf("  %s\n", r.ok() && decoded_ok ? "valid" : "INVALID");
		bad += !(r.ok() && decoded_ok);
	}
	return bad ? 1 : 0;
}
