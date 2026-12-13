/* FCEUXK - AVI 1.0 / OpenDML (AVI 2.0) container writer
 *
 * Ported from Snes9x++ common/avi_writer.h (written for Snes9x++ by the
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

#ifndef FK_AVI_WRITER_H
#define FK_AVI_WRITER_H

#include <array>
#include <cstdint>
#include <cstdio>
#include <vector>

inline constexpr std::uint32_t AviTag(char a, char b, char c, char d)
{
	return std::uint32_t(std::uint8_t(a)) | (std::uint32_t(std::uint8_t(b)) << 8) |
	       (std::uint32_t(std::uint8_t(c)) << 16) | (std::uint32_t(std::uint8_t(d)) << 24);
}

// One stream's header values and its 'strf' payload (BITMAPINFOHEADER or WAVEFORMATEX).
struct AviStream
{
	std::uint32_t handler = 0;
	std::uint32_t scale = 1;
	std::uint32_t rate = 0;
	std::uint32_t sample_size = 0;
	std::uint32_t suggested_size = 0;
	std::vector<std::uint8_t> format;
	std::uint32_t start = 0;
};

// Writes stream 0 (video) and optional stream 1 (audio).
//
// OpenDML mode starts a new 'AVIX' RIFF whenever the current one would pass
// riff_limit, gives every RIFF an ix## standard index per stream and points to
// them from an 'indx' super index in each stream header. The first RIFF also
// gets an idx1 index for AVI 1.0 readers.
//
// Classic mode writes one RIFF with an idx1 index. The caller checks
// legacy_split_due() before each video frame and continues in a new file.
class AviWriter
{
public:
	static const std::uint32_t default_riff_limit = 1024u * 1024 * 1024;
	static const std::uint32_t classic_limit = 2000u * 1024 * 1024;
	static const std::uint32_t max_indexes = 4096;

	AviWriter() {}
	~AviWriter();

	// Takes ownership of the file, including on failure.
	bool open(std::FILE *file, int width, int height, const AviStream &video, const AviStream *audio,
	          std::uint32_t riff_limit = default_riff_limit, bool use_opendml = true);
	bool video(const void *data, std::uint32_t size, bool keyframe = true);
	bool audio(const void *data, std::uint32_t size);
	bool close();
	bool good() const { return file && !failed; }
	bool is_open() const { return file != nullptr; }
	std::uint32_t video_frames() const { return tracks[0].units; }
	std::uint32_t audio_units() const { return tracks[1].units; }
	bool legacy_split_due(std::uint32_t next_bytes) const;

private:
	AviWriter(const AviWriter &);
	AviWriter &operator=(const AviWriter &);

	typedef std::int64_t Offset;

	struct IndexEntry
	{
		std::uint32_t stream;
		std::uint32_t offset;
		std::uint32_t size;
		bool keyframe;
	};

	struct Track
	{
		std::uint32_t tag = 0;
		std::uint32_t units = 0;
		std::uint32_t segment_units = 0;
		std::uint32_t segment_packets = 0;
		std::uint32_t sample_size = 0;
		std::uint32_t indexes = 0;
		std::uint32_t suggested = 0; // dwSuggestedBufferSize written in the header
		std::uint32_t largest = 0;   // largest packet, patched into dwSuggestedBufferSize
		Offset length = 0;
		Offset index_count = 0;
		Offset index_entries = 0;
	};

	std::FILE *file = nullptr;
	bool failed = false;
	bool first_riff = true;
	bool opendml = true;
	int track_count = 0;
	std::uint32_t segment_limit = 0;
	Offset riff_begin = 0;
	Offset riff = 0;
	Offset movi = 0;
	Offset legacy_frames = 0;
	Offset total_frames = 0;
	std::array<Track, 2> tracks;
	std::vector<IndexEntry> entries;

	Offset position();
	bool seek(Offset offset);
	void write(const void *data, std::size_t size);
	void word(std::uint16_t value);
	void dword(std::uint32_t value);
	void qword(std::uint64_t value);
	Offset chunk(std::uint32_t id);
	void finish_chunk(Offset offset);
	void patch(Offset offset, std::uint32_t value);
	void begin_segment();
	void finish_segment();
	void stream_header(int stream, const AviStream &format, int width, int height);
	bool append(unsigned stream, const void *data, std::uint32_t size, bool keyframe);
};

#endif
