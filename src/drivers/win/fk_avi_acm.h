/* FCEUXK - ACM audio encoder for AVI recording
 *
 * Ported from Snes9x++ win32/avi_acm.h (written for Snes9x++ by the
 * FCEUXK author).
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#ifndef FK_AVI_ACM_H
#define FK_AVI_ACM_H

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmreg.h>
#include <msacm.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "fk_avi_writer.h"

// Feeds 16-bit PCM to an AviWriter's audio stream, either directly (PCM) or
// through an ACM codec. Measures the codec's decode delay so the caller can
// align video with the decoded audio.
class AviAcmEncoder
{
public:
	AviAcmEncoder() {}
	~AviAcmEncoder();
	// Shows the system ACM format selector. Returns ACMERR_CANCELED when the user cancels.
	MMRESULT choose(const WAVEFORMATEX &pcm, HWND parent);
	bool use_pcm(WAVEFORMATEX pcm) { return open(pcm, pcm); }
	// Uses a specific codec format without showing the selector.
	bool use_format(const WAVEFORMATEX &pcm, WAVEFORMATEX &selected) { return open(pcm, selected); }
	// Starts a new codec stream for the next file (classic AVI splitting).
	bool restart();
	bool append(const void *pcm, std::size_t size, AviWriter &writer);
	bool finish(AviWriter &writer);
	// Upper bound of the bytes finish() can still write (classic AVI split planning).
	std::uint64_t flush_bound() const;
	const AviStream &format() const { return output; }
	// Codec delay in samples used for compensation: the delay the format declares
	// (MPEGLAYER3WAVEFORMAT.nCodecDelay, as VirtualDub uses it) or, when it declares
	// none, the delay measured by an encode/decode round trip through ACM.
	unsigned delay_samples() const { return codec_delay; }
	unsigned declared_delay_samples() const { return declared_delay; }
	unsigned measured_delay_samples() const { return measured_delay; }
	bool delay_measured() const { return measured; }
	// Format tag of the stored data (the SubFormat tag for WAVE_FORMAT_EXTENSIBLE).
	bool compressing() const { return stream != nullptr; }
	WORD tag() const { return format_tag; }

private:
	AviAcmEncoder(const AviAcmEncoder &);
	AviAcmEncoder &operator=(const AviAcmEncoder &);

	bool open(const WAVEFORMATEX &pcm, WAVEFORMATEX &selected);
	bool convert(AviWriter &writer, bool end);
	bool write_encoded(AviWriter &writer, DWORD size);
	HACMSTREAM stream = nullptr;
	WAVEFORMATEX input_format = {};
	std::vector<BYTE> codec_format;
	AviStream output;
	unsigned codec_delay = 0;
	unsigned declared_delay = 0;
	unsigned measured_delay = 0;
	bool measured = false;
	unsigned pcm_sample_size = 0;
	std::size_t input_block = 0;
	std::size_t minimum_input = 0;
	WORD format_tag = 0;
	DWORD codec_rate = 1;
	DWORD codec_bytes_per_second = 0;
	bool started = false;
	std::vector<BYTE> pending;
	std::vector<BYTE> compressed;
	std::vector<BYTE> encoded;
};

// Finds the highest-bitrate format with this tag that ACM converts to from pcm
// (same rate and channel count, as the selector lists them). The cbSize extra bytes follow.
bool AviAcmFindFormat(const WAVEFORMATEX &pcm, WORD tag, std::vector<BYTE> &format);
// Installs an ACM driver file (.acm exporting DriverProc) for this process only.
bool AviAcmAddLocalDriver(const char *path);

#endif
