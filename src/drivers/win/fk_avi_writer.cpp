/* FCEUXK - AVI 1.0 / OpenDML (AVI 2.0) container writer
 *
 * Ported from Snes9x++ common/avi_writer.cpp (written for Snes9x++ by the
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

#ifndef _WIN32
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#endif

#include "fk_avi_writer.h"

#include <algorithm>
#include <limits>

namespace
{
const std::uint32_t non_keyframe = 0x80000000u; // OpenDML standard index: bit 31 marks delta frames
const std::uint32_t legacy_keyframe = 0x10;     // AVIIF_KEYFRAME
const std::uint32_t riff_tag = AviTag('R', 'I', 'F', 'F');
const std::uint32_t list_tag = AviTag('L', 'I', 'S', 'T');
const std::size_t write_buffer = 1024 * 1024;

std::int64_t tell64(std::FILE *file)
{
#ifdef _WIN32
	return _ftelli64(file);
#else
	return ftello(file);
#endif
}
}

const std::uint32_t AviWriter::default_riff_limit;
const std::uint32_t AviWriter::classic_limit;
const std::uint32_t AviWriter::max_indexes;

AviWriter::~AviWriter()
{
	close();
}

AviWriter::Offset AviWriter::position()
{
	const Offset offset = tell64(file);
	if (offset < 0)
		failed = true;
	return offset;
}

bool AviWriter::seek(Offset offset)
{
	if (offset < 0)
	{
		failed = true;
		return false;
	}
#ifdef _WIN32
	const int error = _fseeki64(file, offset, SEEK_SET);
#else
	const int error = fseeko(file, offset, SEEK_SET);
#endif
	failed |= error != 0;
	return error == 0;
}

void AviWriter::write(const void *data, std::size_t size)
{
	if (size && std::fwrite(data, 1, size, file) != size)
		failed = true;
}

void AviWriter::word(std::uint16_t value)
{
	const std::uint8_t bytes[] = {std::uint8_t(value), std::uint8_t(value >> 8)};
	write(bytes, sizeof(bytes));
}

void AviWriter::dword(std::uint32_t value)
{
	const std::uint8_t bytes[] = {std::uint8_t(value), std::uint8_t(value >> 8),
	                              std::uint8_t(value >> 16), std::uint8_t(value >> 24)};
	write(bytes, sizeof(bytes));
}

void AviWriter::qword(std::uint64_t value)
{
	dword(std::uint32_t(value));
	dword(std::uint32_t(value >> 32));
}

// Writes a chunk header and returns the position of its size field.
AviWriter::Offset AviWriter::chunk(std::uint32_t id)
{
	dword(id);
	const Offset size = position();
	dword(0);
	return size;
}

void AviWriter::patch(Offset offset, std::uint32_t value)
{
	const Offset end = position();
	if (seek(offset))
		dword(value);
	seek(end);
}

void AviWriter::finish_chunk(Offset size_position)
{
	const Offset size = position() - size_position - 4;
	if (size < 0 || size > Offset(std::numeric_limits<std::uint32_t>::max()))
	{
		failed = true;
		return;
	}
	patch(size_position, std::uint32_t(size));
	if (size & 1)
	{
		const std::uint8_t padding = 0;
		write(&padding, 1);
	}
}

void AviWriter::stream_header(int stream, const AviStream &format, int width, int height)
{
	Track &track = tracks[stream];
	track.sample_size = format.sample_size;
	track.tag = stream == 1 ? AviTag('0', '1', 'w', 'b') :
	            format.handler == AviTag('D', 'I', 'B', ' ') ? AviTag('0', '0', 'd', 'b') : AviTag('0', '0', 'd', 'c');
	const Offset list = chunk(list_tag);
	dword(AviTag('s', 't', 'r', 'l'));
	const Offset header = chunk(AviTag('s', 't', 'r', 'h'));
	dword(stream == 0 ? AviTag('v', 'i', 'd', 's') : AviTag('a', 'u', 'd', 's'));
	dword(format.handler);
	dword(0); // flags
	dword(0); // priority and language
	dword(0); // initial frames
	dword(format.scale);
	dword(format.rate);
	dword(format.start);
	track.length = position();
	dword(0);
	track.suggested = format.suggested_size;
	dword(format.suggested_size);
	dword(0xffffffff); // quality
	dword(format.sample_size);
	word(0);
	word(0);
	word(stream == 0 ? static_cast<std::uint16_t>(width) : 0);
	word(stream == 0 ? static_cast<std::uint16_t>(height) : 0);
	finish_chunk(header);

	const Offset format_chunk = chunk(AviTag('s', 't', 'r', 'f'));
	write(format.format.data(), format.format.size());
	finish_chunk(format_chunk);

	if (!opendml)
	{
		finish_chunk(list);
		return;
	}

	// Each super index entry references one RIFF segment's standard index.
	const Offset superindex = chunk(AviTag('i', 'n', 'd', 'x'));
	word(4);
	word(0); // subtype 0, AVI_INDEX_OF_INDEXES
	track.index_count = position();
	dword(0);
	dword(track.tag);
	dword(0);
	dword(0);
	dword(0);
	track.index_entries = position();
	static const std::uint8_t empty[4096] = {0};
	for (std::uint32_t bytes = max_indexes * 16; bytes; bytes -= sizeof(empty))
		write(empty, sizeof(empty));
	finish_chunk(superindex);
	finish_chunk(list);
}

bool AviWriter::open(std::FILE *output, int width, int height, const AviStream &video,
                     const AviStream *audio, std::uint32_t riff_limit, bool use_opendml)
{
	close();
	file = output;
	if (!file)
		return false;
	if (!video.rate || !video.scale || video.format.empty() || width < 1 || height < 1 ||
	    width > 32767 || height > 32767 || riff_limit < 1024 * 1024 ||
	    (audio && (!audio->scale || !audio->rate || audio->format.empty())))
	{
		std::fclose(file);
		file = nullptr;
		return false;
	}
	std::setvbuf(file, nullptr, _IOFBF, write_buffer);
	failed = false;
	first_riff = true;
	opendml = use_opendml;
	tracks = std::array<Track, 2>();
	entries.clear();
	track_count = audio ? 2 : 1;
	// Keep every RIFF below 2 GiB so signed 32-bit readers and idx1 offsets stay valid.
	segment_limit = std::min<std::uint32_t>(riff_limit, 0x7fff0000);
	riff_begin = position();
	riff = chunk(riff_tag);
	dword(AviTag('A', 'V', 'I', ' '));

	const Offset headers = chunk(list_tag);
	dword(AviTag('h', 'd', 'r', 'l'));
	const Offset main = chunk(AviTag('a', 'v', 'i', 'h'));
	dword(std::uint32_t(1000000ull * video.scale / video.rate));
	dword(0); // maximum bytes per second
	dword(0); // padding granularity
	dword(0x110); // AVIF_HASINDEX | AVIF_ISINTERLEAVED
	legacy_frames = position();
	dword(0);
	dword(0); // initial frames
	dword(track_count);
	dword(video.suggested_size);
	dword(width);
	dword(height);
	for (int i = 0; i < 4; i++)
		dword(0);
	finish_chunk(main);
	stream_header(0, video, width, height);
	if (audio)
		stream_header(1, *audio, width, height);

	if (opendml)
	{
		const Offset odml = chunk(list_tag);
		dword(AviTag('o', 'd', 'm', 'l'));
		const Offset extended = chunk(AviTag('d', 'm', 'l', 'h'));
		total_frames = position();
		static const std::uint8_t zeros[248] = {0};
		write(zeros, sizeof(zeros));
		finish_chunk(extended);
		finish_chunk(odml);
	}
	finish_chunk(headers);

	movi = chunk(list_tag);
	dword(AviTag('m', 'o', 'v', 'i'));
	if (failed)
	{
		std::fclose(file);
		file = nullptr;
	}
	return good();
}

void AviWriter::begin_segment()
{
	riff_begin = position();
	riff = chunk(riff_tag);
	dword(AviTag('A', 'V', 'I', 'X'));
	movi = chunk(list_tag);
	dword(AviTag('m', 'o', 'v', 'i'));
}

void AviWriter::finish_segment()
{
	// Both index types count offsets from the 'movi' list type.
	const Offset base = movi + 4;
	for (int stream = 0; opendml && stream < track_count; stream++)
	{
		Track &track = tracks[stream];
		if (!track.segment_packets)
			continue;

		const Offset index_position = position();
		const Offset index = chunk(AviTag('i', 'x', '0', char('0' + stream)));
		word(2);
		word(0x0100); // subtype 0, AVI_INDEX_OF_CHUNKS
		dword(track.segment_packets);
		dword(track.tag);
		qword(base);
		dword(0);
		for (std::size_t i = 0; i < entries.size(); i++)
		{
			const IndexEntry &entry = entries[i];
			if (entry.stream != unsigned(stream))
				continue;
			dword(entry.offset + 8); // Standard indexes point to packet data.
			dword(entry.size | (entry.keyframe ? 0 : non_keyframe));
		}
		finish_chunk(index);

		const Offset end = position();
		if (track.indexes == max_indexes)
			failed = true;
		else if (seek(track.index_entries + 16 * Offset(track.indexes)))
		{
			qword(index_position);
			dword(std::uint32_t(end - index_position));
			dword(track.segment_units);
			++track.indexes;
			seek(end);
		}
	}
	finish_chunk(movi);

	if (first_riff)
	{
		patch(legacy_frames, tracks[0].segment_units);
		const Offset index = chunk(AviTag('i', 'd', 'x', '1'));
		for (std::size_t i = 0; i < entries.size(); i++)
		{
			const IndexEntry &entry = entries[i];
			dword(tracks[entry.stream].tag);
			dword(entry.keyframe ? legacy_keyframe : 0);
			dword(entry.offset); // AVI 1.0 indexes point to packet headers.
			dword(entry.size);
		}
		finish_chunk(index);
		first_riff = false;
	}
	finish_chunk(riff);
	entries.clear();
	for (std::size_t i = 0; i < tracks.size(); i++)
		tracks[i].segment_units = tracks[i].segment_packets = 0;
}

bool AviWriter::append(unsigned stream, const void *data, std::uint32_t size, bool keyframe)
{
	if (!good() || stream >= unsigned(track_count) || size >= non_keyframe ||
	    (size && !data) || (!size && stream != 0))
		return false;
	Track &track = tracks[stream];
	if (track.sample_size && size % track.sample_size)
		return false;
	const std::uint32_t units = track.sample_size ? size / track.sample_size : 1;
	if (units > std::numeric_limits<std::uint32_t>::max() - track.units)
		return false;

	Offset offset = position();
	// Room for this packet's ix## entry (8 bytes), its idx1 entry in the first RIFF
	// (16 bytes) and the index chunk headers.
	const std::uint64_t index_bytes = (entries.size() + 1) * (first_riff ? 24 : 8) + 160;
	if (opendml && !entries.empty() &&
	    std::uint64_t(offset - riff_begin) + 8 + size + 1 + index_bytes > segment_limit)
	{
		finish_segment();
		for (int i = 0; i < track_count; i++)
			if (tracks[i].indexes == max_indexes)
				failed = true;
		if (!good())
			return false;
		begin_segment();
		offset = position();
	}
	if (!good())
		return false;

	dword(track.tag);
	dword(size);
	write(data, size);
	if (size & 1)
	{
		const std::uint8_t padding = 0;
		write(&padding, 1);
	}
	if (!good())
		return false;
	IndexEntry entry = {stream, std::uint32_t(offset - movi - 4), size, keyframe};
	entries.push_back(entry);
	track.units += units;
	track.segment_units += units;
	track.largest = std::max(track.largest, size);
	++track.segment_packets;
	return true;
}

bool AviWriter::video(const void *data, std::uint32_t size, bool keyframe)
{
	return append(0, data, size, keyframe);
}

bool AviWriter::audio(const void *data, std::uint32_t size)
{
	return append(1, data, size, true);
}

bool AviWriter::legacy_split_due(std::uint32_t next_bytes) const
{
	if (!good() || opendml || !tracks[0].units)
		return false;
	const std::int64_t bytes = tell64(file);
	// Leave room for the next packets, their idx1 entries and the idx1 header.
	return bytes >= 0 &&
	       std::uint64_t(bytes) + next_bytes + 64 + (entries.size() + 4) * 16 >= segment_limit;
}

bool AviWriter::close()
{
	if (!file)
		return !failed;
	finish_segment();
	if (opendml)
		patch(total_frames, tracks[0].units);
	for (int i = 0; i < track_count; i++)
	{
		patch(tracks[i].length, tracks[i].units);
		if (tracks[i].largest > tracks[i].suggested)
			patch(tracks[i].length + 4, tracks[i].largest);
		if (opendml)
			patch(tracks[i].index_count, tracks[i].indexes);
	}
	if (std::fflush(file) != 0)
		failed = true;
	const int result = std::fclose(file);
	file = nullptr;
	return !failed && result == 0;
}
