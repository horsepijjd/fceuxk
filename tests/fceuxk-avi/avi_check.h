// FCEUXK AVI structure checker used by the AVI tests and fk_avi_check.exe.
//
// Walks every RIFF in the file, parses hdrl/strl/odml headers, the movi
// lists, idx1 and the OpenDML super and standard indexes, and checks that
// all of them agree with each other and with the stream headers.

#ifndef FK_AVI_CHECK_H
#define FK_AVI_CHECK_H

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace avicheck
{
inline std::uint32_t tag(const char *s)
{
	return std::uint32_t(std::uint8_t(s[0])) | (std::uint32_t(std::uint8_t(s[1])) << 8) |
	       (std::uint32_t(std::uint8_t(s[2])) << 16) | (std::uint32_t(std::uint8_t(s[3])) << 24);
}

inline std::string fourcc(std::uint32_t v)
{
	std::string s;
	for (int i = 0; i < 4; ++i)
	{
		const char c = char(v >> (8 * i));
		s += (c >= 32 && c < 127) ? c : '?';
	}
	return s;
}

struct Packet
{
	std::uint32_t id;
	std::uint64_t header; // absolute offset of the chunk header
	std::uint32_t size;
	bool keyframe;
	unsigned riff;
};

struct Stream
{
	std::uint32_t type = 0, handler = 0, scale = 0, rate = 0, start = 0, length = 0;
	std::uint32_t suggested = 0, sample_size = 0, initial_frames = 0;
	std::vector<std::uint8_t> format;
	bool has_superindex = false;
	std::uint32_t superindex_entries = 0;
	std::uint32_t superindex_id = 0;
	std::vector<Packet> packets;      // in file order from the movi lists
	std::vector<Packet> indexed;      // in OpenDML standard index order (or idx1 for AVI 1.0)
	std::uint64_t bytes = 0;
	// WAVEFORMATEX fields for audio
	std::uint16_t format_tag = 0, channels = 0, block_align = 0, bits = 0;
	std::uint32_t samples_per_sec = 0, avg_bytes = 0;
};

struct Riff
{
	std::uint64_t offset;
	std::uint32_t size;
	std::uint32_t type;
	std::uint64_t movi_fourcc; // offset of the 'movi' list type
	std::uint32_t movi_size;
};

struct Report
{
	std::uint64_t file_size = 0;
	std::uint32_t usec_per_frame = 0, avih_total_frames = 0, avih_streams = 0, avih_flags = 0;
	std::uint32_t width = 0, height = 0;
	bool opendml = false;
	std::uint32_t dmlh_total_frames = 0;
	std::vector<Riff> riffs;
	std::vector<Stream> streams;
	std::uint32_t idx1_entries = 0;
	std::vector<std::string> errors;

	void fail(const std::string &message) { if (errors.size() < 50) errors.push_back(message); }
	bool ok() const { return errors.empty(); }
	std::uint32_t video_frames() const { return streams.empty() ? 0 : std::uint32_t(streams[0].packets.size()); }
	std::uint64_t audio_bytes() const { return streams.size() > 1 ? streams[1].bytes : 0; }
};

class Reader
{
public:
	explicit Reader(const char *path) : file(std::fopen(path, "rb")) {}
	~Reader() { if (file) std::fclose(file); }
	bool good() const { return file != nullptr; }
	std::uint64_t size()
	{
		_fseeki64(file, 0, SEEK_END);
		return std::uint64_t(_ftelli64(file));
	}
	bool read(std::uint64_t offset, void *data, std::size_t length)
	{
		return _fseeki64(file, std::int64_t(offset), SEEK_SET) == 0 && std::fread(data, 1, length, file) == length;
	}
	bool u32(std::uint64_t offset, std::uint32_t &value)
	{
		std::uint8_t b[4];
		if (!read(offset, b, 4))
			return false;
		value = b[0] | (b[1] << 8) | (b[2] << 16) | (std::uint32_t(b[3]) << 24);
		return true;
	}
	std::FILE *file;
};

inline std::uint32_t le32(const std::uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (std::uint32_t(p[3]) << 24); }
inline std::uint16_t le16(const std::uint8_t *p) { return std::uint16_t(p[0] | (p[1] << 8)); }
inline std::uint64_t le64(const std::uint8_t *p) { return le32(p) | (std::uint64_t(le32(p + 4)) << 32); }

inline int stream_of(std::uint32_t id)
{
	const char a = char(id), b = char(id >> 8);
	if (a < '0' || a > '9' || b < '0' || b > '9')
		return -1;
	return (a - '0') * 10 + (b - '0');
}

struct Superindex
{
	std::uint64_t offset;
	std::uint32_t size;
	std::uint32_t duration;
};

// Parses and validates the file. riff_limit is the largest RIFF size allowed.
inline Report check(const char *path, std::uint64_t riff_limit = 0x7fffffff)
{
	Report r;
	Reader in(path);
	if (!in.good())
	{
		r.fail("cannot open file");
		return r;
	}
	r.file_size = in.size();
	std::map<std::uint64_t, std::pair<std::uint32_t, std::uint32_t> > chunks; // header -> id, size
	std::vector<std::vector<Superindex> > superindexes;
	std::vector<std::uint64_t> superindex_pos;
	std::vector<std::uint8_t> idx1;
	std::uint64_t first_movi = 0;

	std::uint64_t at = 0;
	while (at < r.file_size)
	{
		std::uint8_t h[12];
		if (r.file_size - at < 12 || !in.read(at, h, 12))
		{
			r.fail("truncated RIFF header at " + std::to_string(at));
			break;
		}
		Riff riff = {at, le32(h + 4), le32(h + 8), 0, 0};
		if (le32(h) != tag("RIFF"))
		{
			r.fail("expected RIFF at " + std::to_string(at));
			break;
		}
		if (riff.type != (r.riffs.empty() ? tag("AVI ") : tag("AVIX")))
			r.fail("RIFF " + std::to_string(r.riffs.size()) + " has type " + fourcc(riff.type));
		if (riff.size > riff_limit)
			r.fail("RIFF " + std::to_string(r.riffs.size()) + " size " + std::to_string(riff.size) + " exceeds limit");
		const std::uint64_t end = at + 8 + riff.size;
		if (end > r.file_size)
		{
			r.fail("RIFF extends past end of file");
			break;
		}
		const unsigned riff_number = unsigned(r.riffs.size());
		// Walk the RIFF's children.
		std::uint64_t p = at + 12;
		while (p + 8 <= end)
		{
			std::uint8_t c[12] = {0};
			in.read(p, c, 12);
			const std::uint32_t id = le32(c), size = le32(c + 4);
			const std::uint64_t next = p + 8 + size + (size & 1);
			if (next > end)
			{
				r.fail("chunk " + fourcc(id) + " at " + std::to_string(p) + " overruns its RIFF");
				break;
			}
			if (id == tag("LIST") && le32(c + 8) == tag("hdrl") && riff_number == 0)
			{
				std::vector<std::uint8_t> hdrl(size - 4);
				in.read(p + 12, hdrl.data(), hdrl.size());
				std::size_t q = 0;
				while (q + 8 <= hdrl.size())
				{
					const std::uint32_t cid = le32(&hdrl[q]), csize = le32(&hdrl[q + 4]);
					const std::uint8_t *d = &hdrl[q + 8];
					if (q + 8 + csize > hdrl.size())
					{
						r.fail("hdrl child overruns");
						break;
					}
					if (cid == tag("avih") && csize >= 56)
					{
						r.usec_per_frame = le32(d);
						r.avih_flags = le32(d + 12);
						r.avih_total_frames = le32(d + 16);
						r.avih_streams = le32(d + 24);
						r.width = le32(d + 32);
						r.height = le32(d + 36);
					}
					else if (cid == tag("LIST") && le32(d) == tag("strl"))
					{
						Stream s;
						superindexes.push_back(std::vector<Superindex>());
						superindex_pos.push_back(0);
						std::size_t k = 4;
						while (k + 8 <= csize)
						{
							const std::uint32_t sid = le32(d + k), ssize = le32(d + k + 4);
							const std::uint8_t *sd = d + k + 8;
							if (k + 8 + ssize > csize)
							{
								r.fail("strl child overruns");
								break;
							}
							if (sid == tag("strh") && ssize >= 56)
							{
								s.type = le32(sd);
								s.handler = le32(sd + 4);
								s.initial_frames = le32(sd + 16);
								s.scale = le32(sd + 20);
								s.rate = le32(sd + 24);
								s.start = le32(sd + 28);
								s.length = le32(sd + 32);
								s.suggested = le32(sd + 36);
								s.sample_size = le32(sd + 44);
							}
							else if (sid == tag("strf"))
							{
								s.format.assign(sd, sd + ssize);
								if (s.type == tag("auds") && ssize >= 16)
								{
									s.format_tag = le16(sd);
									s.channels = le16(sd + 2);
									s.samples_per_sec = le32(sd + 4);
									s.avg_bytes = le32(sd + 8);
									s.block_align = le16(sd + 12);
									s.bits = le16(sd + 14);
								}
							}
							else if (sid == tag("indx") && ssize >= 24)
							{
								s.has_superindex = true;
								const std::uint16_t longs = le16(sd);
								const std::uint8_t subtype = sd[2], type = sd[3];
								if (longs != 4 || subtype != 0 || type != 0)
									r.fail("superindex header is not AVI_INDEX_OF_INDEXES");
								s.superindex_entries = le32(sd + 4);
								s.superindex_id = le32(sd + 8);
								if (24 + std::uint64_t(s.superindex_entries) * 16 > ssize)
									r.fail("superindex entry count exceeds its chunk");
								else
									for (std::uint32_t e = 0; e < s.superindex_entries; ++e)
									{
										const std::uint8_t *ed = sd + 24 + 16 * e;
										Superindex si = {le64(ed), le32(ed + 8), le32(ed + 12)};
										superindexes.back().push_back(si);
									}
							}
							k += 8 + ssize + (ssize & 1);
						}
						r.streams.push_back(s);
					}
					else if (cid == tag("LIST") && le32(d) == tag("odml"))
					{
						r.opendml = true;
						if (csize >= 16 && le32(d + 4) == tag("dmlh"))
							r.dmlh_total_frames = le32(d + 12);
						else
							r.fail("odml list without dmlh");
					}
					q += 8 + csize + (csize & 1);
				}
			}
			else if (id == tag("LIST") && le32(c + 8) == tag("movi"))
			{
				riff.movi_fourcc = p + 8;
				riff.movi_size = size;
				if (riff_number == 0)
					first_movi = p + 8;
				std::uint64_t m = p + 12;
				const std::uint64_t movi_end = p + 8 + size;
				while (m + 8 <= movi_end)
				{
					std::uint8_t mh[8];
					in.read(m, mh, 8);
					const std::uint32_t mid = le32(mh), msize = le32(mh + 4);
					if (m + 8 + msize > movi_end)
					{
						r.fail("movi chunk overruns at " + std::to_string(m));
						break;
					}
					const int stream = stream_of(mid);
					if (mid == tag("ix00") || mid == tag("ix01"))
					{
						// standard index, recorded in chunks for lookup from the superindex
					}
					else if (stream >= 0 && stream < int(r.streams.size()))
					{
						Packet pk = {mid, m, msize, true, riff_number};
						r.streams[stream].packets.push_back(pk);
						r.streams[stream].bytes += msize;
					}
					else if (mid != tag("JUNK"))
						r.fail("unknown chunk " + fourcc(mid) + " in movi");
					chunks[m] = std::make_pair(mid, msize);
					m += 8 + msize + (msize & 1);
				}
				if (m != movi_end)
					r.fail("movi list size does not match its chunks");
			}
			else if (id == tag("idx1"))
			{
				if (riff_number != 0)
					r.fail("idx1 outside the first RIFF");
				idx1.resize(size);
				in.read(p + 8, idx1.data(), size);
			}
			p = next;
		}
		if (p != end && p != end + 1)
			r.fail("RIFF children do not fill the RIFF");
		r.riffs.push_back(riff);
		at = end + (riff.size & 1);
	}
	if (at != r.file_size)
		r.fail("file has trailing bytes after the last RIFF");

	// Header checks.
	if (r.streams.empty() || r.streams[0].type != tag("vids"))
	{
		r.fail("first stream is not video");
		return r;
	}
	if (r.avih_streams != r.streams.size())
		r.fail("avih dwStreams does not match strl count");
	if (!(r.avih_flags & 0x10))
		r.fail("avih lacks AVIF_HASINDEX");
	const Stream &v = r.streams[0];
	if (!v.rate || !v.scale)
		r.fail("video rate or scale is zero");
	else if (r.usec_per_frame != std::uint32_t(1000000ull * v.scale / v.rate))
		r.fail("avih dwMicroSecPerFrame does not match video rate/scale");
	if (v.length != v.packets.size())
		r.fail("video dwLength " + std::to_string(v.length) + " != frames " + std::to_string(v.packets.size()));
	std::uint32_t first_riff_frames = 0;
	for (std::size_t i = 0; i < v.packets.size(); ++i)
		first_riff_frames += v.packets[i].riff == 0;
	if (r.avih_total_frames != first_riff_frames)
		r.fail("avih dwTotalFrames " + std::to_string(r.avih_total_frames) + " != first RIFF frames " +
		       std::to_string(first_riff_frames));
	if (r.opendml && r.dmlh_total_frames != v.packets.size())
		r.fail("dmlh dwTotalFrames does not match frame count");
	if (!r.opendml && r.riffs.size() != 1)
		r.fail("AVIX RIFFs without an odml header");
	for (std::size_t s = 1; s < r.streams.size(); ++s)
	{
		Stream &a = r.streams[s];
		if (a.type != tag("auds"))
		{
			r.fail("second stream is not audio");
			continue;
		}
		if (!a.block_align || !a.scale || !a.rate)
			r.fail("audio block align, scale or rate is zero");
		if (a.sample_size)
		{
			if (a.sample_size != a.block_align)
				r.fail("audio dwSampleSize != nBlockAlign");
			for (std::size_t i = 0; i < a.packets.size(); ++i)
				if (a.packets[i].size % a.sample_size)
				{
					r.fail("audio chunk not a whole number of blocks");
					break;
				}
			if (a.length != a.bytes / a.sample_size)
				r.fail("audio dwLength " + std::to_string(a.length) + " != blocks " +
				       std::to_string(a.bytes / a.sample_size));
		}
		else if (a.length != a.packets.size())
			r.fail("VBR audio dwLength != packet count");
		if (a.format_tag == 1)
		{
			if (a.scale != a.block_align || a.rate != a.avg_bytes)
				r.fail("PCM audio scale/rate do not match nBlockAlign/nAvgBytesPerSec");
			if (a.block_align != a.channels * a.bits / 8 || a.avg_bytes != a.samples_per_sec * a.block_align)
				r.fail("PCM WAVEFORMATEX is inconsistent");
		}
	}

	// idx1: first RIFF packets in file order, offsets relative to the 'movi' list type.
	if (idx1.size() % 16)
		r.fail("idx1 size is not a multiple of 16");
	r.idx1_entries = std::uint32_t(idx1.size() / 16);
	{
		std::vector<Packet> first;
		for (std::size_t s = 0; s < r.streams.size(); ++s)
			for (std::size_t i = 0; i < r.streams[s].packets.size(); ++i)
				if (r.streams[s].packets[i].riff == 0)
					first.push_back(r.streams[s].packets[i]);
		if (first.size() != r.idx1_entries)
			r.fail("idx1 has " + std::to_string(r.idx1_entries) + " entries for " + std::to_string(first.size()) +
			       " first RIFF packets");
		for (std::uint32_t e = 0; e < r.idx1_entries; ++e)
		{
			const std::uint8_t *d = &idx1[16 * e];
			const std::uint32_t id = le32(d), flags = le32(d + 4), offset = le32(d + 8), size = le32(d + 12);
			const std::uint64_t header = first_movi + offset;
			std::map<std::uint64_t, std::pair<std::uint32_t, std::uint32_t> >::const_iterator it = chunks.find(header);
			if (it == chunks.end() || it->second.first != id || it->second.second != size)
			{
				r.fail("idx1 entry " + std::to_string(e) + " does not point to a matching chunk");
				break;
			}
			const int stream = stream_of(id);
			if (!r.opendml && stream >= 0 && stream < int(r.streams.size()))
			{
				Packet pk = {id, header, size, (flags & 0x10) != 0, 0};
				r.streams[stream].indexed.push_back(pk);
			}
		}
	}

	// OpenDML super index -> standard indexes -> packets.
	for (std::size_t s = 0; s < r.streams.size(); ++s)
	{
		Stream &st = r.streams[s];
		if (r.opendml != st.has_superindex)
		{
			r.fail("stream " + std::to_string(s) + " superindex presence does not match odml");
			continue;
		}
		if (!r.opendml)
			continue;
		std::uint64_t duration = 0;
		for (std::size_t e = 0; e < superindexes[s].size(); ++e)
		{
			const Superindex &si = superindexes[s][e];
			std::uint8_t h[32];
			if (!in.read(si.offset, h, 32))
			{
				r.fail("superindex entry points past end of file");
				break;
			}
			const std::uint32_t id = le32(h), size = le32(h + 4);
			const std::uint32_t expected = tag(s == 0 ? "ix00" : "ix01");
			if (id != expected || si.size != size + 8 || le16(h + 8) != 2 || h[10] != 0 || h[11] != 1)
			{
				r.fail("superindex entry " + std::to_string(e) + " does not point to a valid " + fourcc(expected));
				break;
			}
			const std::uint32_t count = le32(h + 12);
			const std::uint32_t chunk_id = le32(h + 16);
			const std::uint64_t base = le64(h + 20);
			if (chunk_id != st.superindex_id || 24 + std::uint64_t(count) * 8 > size)
			{
				r.fail("standard index header is inconsistent");
				break;
			}
			std::vector<std::uint8_t> entries(std::size_t(count) * 8);
			in.read(si.offset + 32, entries.data(), entries.size());
			std::uint64_t units = 0;
			for (std::uint32_t k = 0; k < count; ++k)
			{
				const std::uint32_t off = le32(&entries[8 * k]), word = le32(&entries[8 * k + 4]);
				const std::uint32_t psize = word & 0x7fffffffu;
				const std::uint64_t header = base + off - 8;
				std::map<std::uint64_t, std::pair<std::uint32_t, std::uint32_t> >::const_iterator it = chunks.find(header);
				if (it == chunks.end() || it->second.first != chunk_id || it->second.second != psize)
				{
					r.fail("standard index entry does not point to a matching chunk at " + std::to_string(header));
					break;
				}
				Packet pk = {chunk_id, header, psize, (word & 0x80000000u) == 0, 0};
				st.indexed.push_back(pk);
				units += st.sample_size ? psize / st.sample_size : 1;
			}
			if (units != si.duration)
				r.fail("superindex duration does not match its standard index");
			duration += si.duration;
		}
		if (duration != st.length)
			r.fail("stream " + std::to_string(s) + " superindex durations " + std::to_string(duration) +
			       " != dwLength " + std::to_string(st.length));
	}
	for (std::size_t s = 0; s < r.streams.size(); ++s)
	{
		const Stream &st = r.streams[s];
		bool same = st.indexed.size() == st.packets.size();
		for (std::size_t i = 0; same && i < st.packets.size(); ++i)
			same = st.indexed[i].header == st.packets[i].header;
		if (!same)
			r.fail("stream " + std::to_string(s) + " index does not list every packet in order");
	}
	return r;
}
}

#endif
