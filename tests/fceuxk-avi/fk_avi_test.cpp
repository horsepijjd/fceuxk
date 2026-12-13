// FCEUXK AVI recorder test.
//
// Drives FkAviRecorder (src/drivers/win/fk_avi_recorder.cpp) with synthetic
// frames and audio and validates every output file with avi_check.h:
//   opendml   OpenDML PCM recording past 4 GiB, frames read back through the
//             super index from beyond 4 GiB
//   split     classic AVI split at the default 2000 MiB into name_part2.avi
//   dwstart   codec delay compensation with a fixed delay, dwStart on and off
//   rates     PAL frame rate, sound rate change during the recording, no audio
//   acm       every installed ACM codec among MP3, IMA ADPCM, MS ADPCM and GSM 6.10,
//             with the measured codec delay, dwStart on and off
//   vcm       compressed video through Microsoft Video 1 when it is installed
//
// Usage: fk_avi_test.exe <output dir> [test ...]   (default: all tests)
// Large outputs are deleted after each test unless FK_AVI_KEEP=1.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmreg.h>
#include <msacm.h>
#include <vfw.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../../src/drivers/win/fk_avi_recorder.h"
#include "avi_check.h"

#pragma comment(lib, "msacm32.lib")
#pragma comment(lib, "vfw32.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "user32.lib")

namespace
{
const int width = 256;
const int height = 240;
const std::uint32_t ntsc_fps = 1008307711u; // FCEUI_GetDesiredFPS() for NTSC, 24 fractional bits
const std::uint32_t pal_fps = 838977920u;   // PAL
const std::uint32_t fps_scale = 1u << 24;
const std::uint64_t four_gib = 4ull << 30;

int failures = 0;
std::string out_dir;
bool keep_files = false;

void fail(const std::string &test, const std::string &message)
{
	std::printf("  FAIL [%s] %s\n", test.c_str(), message.c_str());
	++failures;
}

void expect(bool condition, const std::string &test, const std::string &message)
{
	if (!condition)
		fail(test, message);
}

std::string path_of(const std::string &name)
{
	return out_dir + "\\" + name;
}

void remove_file(const std::string &path)
{
	if (!keep_files)
		DeleteFileA(path.c_str());
}

std::uint64_t file_size(const std::string &path)
{
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &data))
		return 0;
	return (std::uint64_t(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
}

bool exists(const std::string &path)
{
	return GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::int16_t audio_sample(std::uint64_t n)
{
	return std::int16_t(int(n * 37 % 20000) - 10000);
}

// Produces frames stamped with their number and per-frame audio the way the
// emulator does (sample rate / frame rate, remainder carried).
struct Source
{
	std::vector<std::uint8_t> picture;
	std::vector<std::int16_t> audio;
	std::uint64_t samples = 0;
	std::uint32_t rate, scale;

	Source(std::uint32_t r, std::uint32_t s) : picture(std::size_t(width) * height * 3), rate(r), scale(s)
	{
		for (std::size_t i = 0; i < picture.size(); ++i)
			picture[i] = std::uint8_t(i * 7);
	}
	const void *frame(std::uint32_t number)
	{
		std::memcpy(picture.data(), &number, sizeof(number));
		return picture.data();
	}
	unsigned samples_for(std::uint64_t frame, unsigned sample_rate) const
	{
		const std::uint64_t clock = std::uint64_t(sample_rate) * scale;
		return unsigned((frame + 1) * clock / rate - frame * clock / rate);
	}
	const std::int16_t *make_audio(unsigned count)
	{
		audio.resize(count);
		for (unsigned i = 0; i < count; ++i)
			audio[i] = audio_sample(samples + i);
		samples += count;
		return audio.data();
	}
};

bool read_at(const std::string &path, std::uint64_t offset, void *data, std::size_t size)
{
	std::FILE *file = std::fopen(path.c_str(), "rb");
	if (!file)
		return false;
	const bool ok = _fseeki64(file, std::int64_t(offset), SEEK_SET) == 0 && std::fread(data, 1, size, file) == size;
	std::fclose(file);
	return ok;
}

std::uint32_t frame_stamp(const std::string &path, const avicheck::Packet &packet)
{
	std::uint32_t stamp = 0xffffffffu;
	read_at(path, packet.header + 8, &stamp, sizeof(stamp));
	return stamp;
}

bool report_ok(const std::string &test, const std::string &path, const avicheck::Report &report)
{
	for (std::size_t i = 0; i < report.errors.size(); ++i)
		fail(test, path + ": " + report.errors[i]);
	return report.ok();
}

std::uint64_t audio_blocks(const avicheck::Report &report)
{
	if (report.streams.size() < 2 || !report.streams[1].block_align)
		return 0;
	return report.audio_bytes() / report.streams[1].block_align;
}

void print_report(const std::string &path, const avicheck::Report &r)
{
	std::printf("    %s: %.2f MiB, %u RIFF(s), %s, video %u frames (dwLength %u, dwStart %u, rate %u/%u)",
	            path.substr(path.find_last_of('\\') + 1).c_str(), r.file_size / 1048576.0, unsigned(r.riffs.size()),
	            r.opendml ? "OpenDML" : "AVI 1.0", r.video_frames(), r.streams.empty() ? 0 : r.streams[0].length,
	            r.streams.empty() ? 0 : r.streams[0].start, r.streams.empty() ? 0 : r.streams[0].rate,
	            r.streams.empty() ? 0 : r.streams[0].scale);
	if (r.streams.size() > 1)
	{
		const avicheck::Stream &a = r.streams[1];
		std::printf(", audio tag 0x%04x %u packets dwLength %u rate %u/%u align %u", a.format_tag,
		            unsigned(a.packets.size()), a.length, a.rate, a.scale, a.block_align);
	}
	std::printf("\n");
}

FkAviOptions test_options()
{
	FkAviOptions options;
	options.chooseVideoCodec = false;
	return options;
}

// Opens the file with the Windows AVIFile reader (an independent parser) and
// checks the video and audio stream lengths, the video start and the first
// real frame's contents. Returns the AVIFile video length (0 on failure).
long vfw_check(const std::string &test, const std::string &path, long frames, long start, long audio_length,
               std::uint32_t frame_index = 0, std::uint32_t expected_stamp = 0, bool strict = true)
{
	AVIFileInit();
	PAVIFILE file = nullptr;
	long length = 0;
	if (AVIFileOpenA(&file, path.c_str(), OF_READ | OF_SHARE_DENY_WRITE, nullptr) != 0)
	{
		fail(test, "AVIFile cannot open " + path);
		AVIFileExit();
		return 0;
	}
	PAVISTREAM video = nullptr, audio = nullptr;
	if (AVIFileGetStream(file, &video, streamtypeVIDEO, 0) != 0)
		fail(test, "AVIFile finds no video stream");
	else
	{
		length = AVIStreamLength(video);
		const long first = AVIStreamStart(video);
		std::printf("    AVIFile reader: video start %ld length %ld", first, length);
		if (strict)
		{
			expect(length == frames, test, "AVIFile video length " + std::to_string(length));
			expect(first == start, test, "AVIFile video start " + std::to_string(first));
		}
		std::vector<std::uint8_t> picture(std::size_t(width) * height * 3 + 4096);
		LONG bytes = 0, samples = 0;
		if (AVIStreamRead(video, first + long(frame_index), 1, picture.data(), LONG(picture.size()), &bytes,
		                  &samples) != 0 || bytes < 4)
		{
			if (strict)
				fail(test, "AVIFile cannot read frame " + std::to_string(frame_index));
			else
				std::printf(" (cannot read frame %u)", frame_index);
		}
		else
		{
			std::uint32_t stamp;
			std::memcpy(&stamp, picture.data(), sizeof(stamp));
			expect(stamp == expected_stamp, test, "AVIFile frame " + std::to_string(frame_index) + " is not source frame " +
			       std::to_string(expected_stamp));
		}
		AVIStreamRelease(video);
	}
	if (audio_length >= 0)
	{
		if (AVIFileGetStream(file, &audio, streamtypeAUDIO, 0) != 0)
			fail(test, "AVIFile finds no audio stream");
		else
		{
			const long got = AVIStreamLength(audio);
			std::printf(", audio start %ld length %ld", AVIStreamStart(audio), got);
			if (strict)
				expect(got == audio_length, test, "AVIFile audio length " + std::to_string(got));
			AVIStreamRelease(audio);
		}
	}
	std::printf("\n");
	AVIFileRelease(file);
	AVIFileExit();
	return length;
}

// Records `frames` frames with matching audio. Returns false when the recorder fails.
bool record(const std::string &test, FkAviRecorder &recorder, Source &source, std::uint32_t frames,
            unsigned sample_rate, std::uint32_t first = 0)
{
	for (std::uint32_t f = first; f < first + frames; ++f)
	{
		if (sample_rate)
		{
			const unsigned count = source.samples_for(f, sample_rate);
			if (!recorder.addAudio(source.make_audio(count), count, sample_rate))
			{
				fail(test, "addAudio failed at frame " + std::to_string(f));
				return false;
			}
		}
		if (!recorder.addVideo(source.frame(f)))
		{
			fail(test, "addVideo failed at frame " + std::to_string(f));
			return false;
		}
	}
	return true;
}

std::uint32_t frames_for_bytes(std::uint64_t bytes, unsigned sample_rate)
{
	const std::uint64_t per_frame = std::uint64_t(width) * height * 3 + 8 + sample_rate * 2 / 60 + 8;
	return std::uint32_t(bytes / per_frame + 1);
}

void test_opendml()
{
	const std::string test = "opendml";
	std::printf("[%s] OpenDML PCM recording past 4 GiB\n", test.c_str());
	const std::string path = path_of("fk_opendml.avi");
	const unsigned sample_rate = 44100;
	FkAviSettings settings;
	settings.acmCompression = false;
	FkAviRecorder recorder;
	if (recorder.begin(path.c_str(), width, height, ntsc_fps, fps_scale, sample_rate, settings, test_options()) !=
	    FkAviRecorder::BEGIN_STARTED)
	{
		fail(test, "begin failed");
		return;
	}
	Source source(ntsc_fps, fps_scale);
	const std::uint32_t frames = frames_for_bytes(four_gib + (300ull << 20), sample_rate);
	const bool recorded = record(test, recorder, source, frames, sample_rate);
	expect(recorder.close(), test, "close failed");
	expect(recorder.partNumber() == 1, test, "OpenDML recording used more than one file");
	expect(!exists(path_of("fk_opendml_part2.avi")), test, "OpenDML recording created a _part2 file");
	if (recorded)
	{
		const avicheck::Report r = avicheck::check(path.c_str(), AviWriter::default_riff_limit);
		print_report(path, r);
		report_ok(test, path, r);
		expect(r.file_size > four_gib, test, "file is not larger than 4 GiB");
		expect(r.opendml, test, "no odml header");
		expect(r.riffs.size() >= 5, test, "expected at least 5 RIFFs, got " + std::to_string(r.riffs.size()));
		expect(r.video_frames() == frames, test, "video frames " + std::to_string(r.video_frames()) + " != " +
		       std::to_string(frames));
		expect(r.dmlh_total_frames == frames, test, "dmlh dwTotalFrames mismatch");
		expect(r.idx1_entries > 0 && r.avih_total_frames < frames, test, "idx1/avih should cover only the first RIFF");
		expect(audio_blocks(r) == source.samples, test, "audio samples " + std::to_string(audio_blocks(r)) + " != " +
		       std::to_string(source.samples));
		expect(!r.streams.empty() && r.streams[0].start == 0, test, "video dwStart is not 0 for PCM");
		expect(!r.streams.empty() && r.streams[0].rate == ntsc_fps && r.streams[0].scale == fps_scale, test,
		       "video rate/scale mismatch");
		expect(r.streams.size() == 2 && r.streams[1].scale == 2 && r.streams[1].rate == sample_rate * 2 &&
		       r.streams[1].sample_size == 2 && r.streams[1].block_align == 2, test, "PCM audio header mismatch");
		// Seek through the indexes to frames stored past 4 GiB and check their contents.
		unsigned checked = 0, beyond = 0;
		if (!r.streams.empty())
		{
			const std::vector<avicheck::Packet> &indexed = r.streams[0].indexed;
			for (std::size_t i = 0; i < indexed.size(); i += (indexed[i].header > four_gib ? 97 : 1009))
			{
				++checked;
				beyond += indexed[i].header > four_gib;
				if (frame_stamp(path, indexed[i]) != i)
				{
					fail(test, "frame " + std::to_string(i) + " read through the index has the wrong contents");
					break;
				}
			}
			if (!indexed.empty() && frame_stamp(path, indexed.back()) != indexed.size() - 1)
				fail(test, "last frame read through the index has the wrong contents");
		}
		expect(beyond > 0, test, "no indexed frame lies past 4 GiB");
		std::printf("    seek check: %u frames read through the super index, %u of them past 4 GiB\n", checked, beyond);
		// Informational: the Windows AVIFile reader only indexes the first RIFF (idx1).
		const long seen = vfw_check(test, path, long(frames), 0, long(source.samples), frames - 1, frames - 1, false);
		(void)seen;
	}
	remove_file(path);
}

void test_split()
{
	const std::string test = "split";
	std::printf("[%s] classic AVI split at 2000 MiB\n", test.c_str());
	const std::string path = path_of("fk_split.avi");
	const std::string part2 = path_of("fk_split_part2.avi");
	const std::string part3 = path_of("fk_split_part3.avi");
	DeleteFileA(part2.c_str());
	DeleteFileA(part3.c_str());
	const unsigned sample_rate = 48000;
	FkAviSettings settings;
	settings.opendml = false;
	settings.acmCompression = false;
	FkAviRecorder recorder;
	if (recorder.begin(path.c_str(), width, height, ntsc_fps, fps_scale, sample_rate, settings, test_options()) !=
	    FkAviRecorder::BEGIN_STARTED)
	{
		fail(test, "begin failed");
		return;
	}
	Source source(ntsc_fps, fps_scale);
	const std::uint32_t frames = frames_for_bytes(2300ull << 20, sample_rate);
	const bool recorded = record(test, recorder, source, frames, sample_rate);
	expect(recorder.partNumber() == 2, test, "expected 2 parts, got " + std::to_string(recorder.partNumber()));
	expect(recorder.close(), test, "close failed");
	if (recorded)
	{
		std::uint64_t total_frames = 0, total_audio = 0;
		const std::string parts[] = {path, part2};
		for (int i = 0; i < 2; ++i)
		{
			const avicheck::Report r = avicheck::check(parts[i].c_str(), AviWriter::classic_limit);
			print_report(parts[i], r);
			report_ok(test, parts[i], r);
			expect(!r.opendml && r.riffs.size() == 1, test, parts[i] + " is not a single-RIFF AVI 1.0 file");
			expect(r.file_size < AviWriter::classic_limit, test, parts[i] + " is not below 2000 MiB");
			expect(r.avih_total_frames == r.video_frames(), test, parts[i] + " avih dwTotalFrames mismatch");
			if (i == 0)
				expect(r.file_size > AviWriter::classic_limit - (16u << 20), test, "first part split too early");
			if (!r.streams.empty() && !r.streams[0].indexed.empty())
				expect(frame_stamp(parts[i], r.streams[0].indexed[0]) == total_frames, test,
				       parts[i] + " does not continue at the next frame");
			vfw_check(test, parts[i], long(r.video_frames()), 0, long(audio_blocks(r)), 0, std::uint32_t(total_frames));
			total_frames += r.video_frames();
			total_audio += audio_blocks(r);
		}
		expect(!exists(part3), test, "unexpected third part");
		expect(total_frames == frames, test, "frames across parts " + std::to_string(total_frames) + " != " +
		       std::to_string(frames));
		expect(total_audio == source.samples, test, "audio samples across parts " + std::to_string(total_audio) +
		       " != " + std::to_string(source.samples));
	}
	remove_file(path);
	remove_file(part2);
	remove_file(part3);
}

// Fixed 1000-sample delay at 44100 Hz NTSC: 2 frames (1467.6 samples) cover it with 467 samples of silence.
void test_dwstart()
{
	const unsigned sample_rate = 44100;
	const unsigned delay = 1000;
	for (int use_dwstart = 1; use_dwstart >= 0; --use_dwstart)
	{
		const std::string test = use_dwstart ? "dwstart-on" : "dwstart-off";
		std::printf("[%s] fixed %u-sample codec delay, %s\n", test.c_str(), delay,
		            use_dwstart ? "dwStart" : "frame compensation");
		const std::string path = path_of("fk_" + test + ".avi");
		FkAviSettings settings;
		settings.acmCompression = false;
		settings.useDwStart = use_dwstart != 0;
		FkAviOptions options = test_options();
		options.codecDelayOverride = int(delay);
		FkAviRecorder recorder;
		if (recorder.begin(path.c_str(), width, height, ntsc_fps, fps_scale, sample_rate, settings, options) !=
		    FkAviRecorder::BEGIN_STARTED)
		{
			fail(test, "begin failed");
			continue;
		}
		expect(recorder.compensationFrames() == 2, test, "compensation frames " +
		       std::to_string(recorder.compensationFrames()) + " != 2");
		expect(recorder.leadingSilenceSamples() == 467, test, "leading silence " +
		       std::to_string(recorder.leadingSilenceSamples()) + " != 467");
		Source source(ntsc_fps, fps_scale);
		const std::uint32_t frames = 300;
		record(test, recorder, source, frames, sample_rate);
		expect(recorder.close(), test, "close failed");
		const avicheck::Report r = avicheck::check(path.c_str());
		print_report(path, r);
		if (!report_ok(test, path, r) || r.streams.size() != 2)
			continue;
		const std::uint32_t held = use_dwstart ? 0 : 2;
		expect(r.streams[0].start == (use_dwstart ? 2u : 0u), test, "video dwStart " +
		       std::to_string(r.streams[0].start));
		expect(r.streams[1].start == 0, test, "audio dwStart is not 0");
		expect(r.video_frames() == frames + held, test, "video frames " + std::to_string(r.video_frames()));
		for (std::uint32_t i = 0; i < r.video_frames() && i < 8; ++i)
		{
			const std::uint32_t expected = i < held ? 0 : i - held;
			expect(frame_stamp(path, r.streams[0].indexed[i]) == expected, test,
			       "frame " + std::to_string(i) + " is not frame " + std::to_string(expected));
		}
		vfw_check(test, path, long(r.video_frames()), long(r.streams[0].start), long(audio_blocks(r)), held, 0);
		expect(audio_blocks(r) == source.samples + 467, test, "audio samples " + std::to_string(audio_blocks(r)) +
		       " != " + std::to_string(source.samples + 467));
		// The audio stream starts with the silence, then the first real sample.
		std::vector<std::int16_t> head(468);
		std::uint64_t offset = r.streams[1].packets[0].header + 8;
		bool read = r.streams[1].packets[0].size >= 467 * 2 && read_at(path, offset, head.data(), 467 * 2);
		if (read && r.streams[1].packets[0].size == 467 * 2)
			read = read_at(path, r.streams[1].packets[1].header + 8, &head[467], 2);
		else if (read)
			read = read_at(path, offset + 467 * 2, &head[467], 2);
		bool silent = read;
		for (int i = 0; i < 467 && silent; ++i)
			silent = head[i] == 0;
		expect(silent, test, "audio does not start with 467 silent samples");
		expect(read && head[467] == audio_sample(0), test, "first recorded sample does not follow the silence");
		// Decoded audio is delayed by `delay` samples: sample 0 plays at (467 + 1000) / 44100 s,
		// which is the start of video frame 2 (the first real frame, or dwStart = 2).
		const double audio_time = double(467 + delay) / sample_rate;
		const double video_time = 2.0 * fps_scale / ntsc_fps;
		expect(audio_time <= video_time && video_time - audio_time < 1.0 / sample_rate, test,
		       "audio and video are not aligned");
		remove_file(path);
	}
}

void test_rates()
{
	{
		const std::string test = "pal-rate-change";
		std::printf("[%s] PAL frame rate, sound rate 44100 -> 48000 -> 22050 during the recording\n", test.c_str());
		const std::string path = path_of("fk_pal.avi");
		FkAviSettings settings;
		settings.acmCompression = false;
		FkAviRecorder recorder;
		if (recorder.begin(path.c_str(), width, 240, pal_fps, fps_scale, 44100, settings, test_options()) !=
		    FkAviRecorder::BEGIN_STARTED)
			fail(test, "begin failed");
		else
		{
			Source source(pal_fps, fps_scale);
			record(test, recorder, source, 500, 44100, 0);
			record(test, recorder, source, 500, 48000, 500);
			record(test, recorder, source, 500, 22050, 1000);
			expect(recorder.close(), test, "close failed");
			const avicheck::Report r = avicheck::check(path.c_str());
			print_report(path, r);
			if (report_ok(test, path, r) && r.streams.size() == 2)
			{
				expect(std::uint64_t(r.streams[0].rate) * fps_scale == std::uint64_t(pal_fps) * r.streams[0].scale,
				       test, "PAL rate/scale do not give the PAL frame rate");
				expect(r.streams[1].rate == 88200, test, "audio rate is not 44100 Hz");
				// 1500 PAL frames at 44100 Hz.
				const double expected = 1500.0 * fps_scale / pal_fps * 44100;
				const double got = double(audio_blocks(r));
				expect(got > expected - 4 && got < expected + 4, test, "audio samples " + std::to_string(got) +
				       " differ from the " + std::to_string(expected) + " expected after resampling");
			}
		}
		remove_file(path);
	}
	{
		const std::string test = "no-audio";
		std::printf("[%s] recording without sound\n", test.c_str());
		const std::string path = path_of("fk_noaudio.avi");
		FkAviRecorder recorder;
		if (recorder.begin(path.c_str(), width, 224, ntsc_fps, fps_scale, 0, FkAviSettings(), test_options()) !=
		    FkAviRecorder::BEGIN_STARTED)
			fail(test, "begin failed");
		else
		{
			Source source(ntsc_fps, fps_scale);
			source.picture.resize(std::size_t(width) * 224 * 3);
			record(test, recorder, source, 120, 0);
			expect(recorder.close(), test, "close failed");
			const avicheck::Report r = avicheck::check(path.c_str());
			print_report(path, r);
			if (report_ok(test, path, r))
			{
				expect(r.streams.size() == 1 && r.avih_streams == 1, test, "expected one stream");
				expect(r.video_frames() == 120 && r.height == 224, test, "frame count or height mismatch");
				vfw_check(test, path, 120, 0, -1);
			}
		}
		remove_file(path);
	}
}

struct FoundFormat
{
	WORD tag;
	std::vector<BYTE> format;
	std::string name;
};

struct EnumContext
{
	DWORD rate;
	std::vector<FoundFormat> *found;
};

BOOL CALLBACK enum_format(HACMDRIVERID, LPACMFORMATDETAILS details, DWORD_PTR instance, DWORD)
{
	const EnumContext &context = *reinterpret_cast<const EnumContext *>(instance);
	std::vector<FoundFormat> &found = *context.found;
	const WAVEFORMATEX *wfx = details->pwfx;
	if (wfx->nChannels != 1 || wfx->nSamplesPerSec != context.rate || wfx->wFormatTag == WAVE_FORMAT_PCM)
		return TRUE;
	for (std::size_t i = 0; i < found.size(); ++i)
		if (found[i].tag == wfx->wFormatTag)
		{
			// Keep the first rate that has the codec, and its highest bitrate.
			const WAVEFORMATEX *old = reinterpret_cast<const WAVEFORMATEX *>(found[i].format.data());
			if (old->nSamplesPerSec == wfx->nSamplesPerSec && wfx->nAvgBytesPerSec > old->nAvgBytesPerSec)
			{
				const BYTE *raw = reinterpret_cast<const BYTE *>(wfx);
				found[i].format.assign(raw, raw + sizeof(WAVEFORMATEX) + wfx->cbSize);
				found[i].name = details->szFormat;
			}
			return TRUE;
		}
	FoundFormat f;
	f.tag = wfx->wFormatTag;
	const BYTE *raw = reinterpret_cast<const BYTE *>(wfx);
	f.format.assign(raw, raw + sizeof(WAVEFORMATEX) + wfx->cbSize);
	f.name = details->szFormat;
	found.push_back(f);
	return TRUE;
}

WAVEFORMATEX mono_pcm(DWORD rate)
{
	WAVEFORMATEX pcm = {};
	pcm.wFormatTag = WAVE_FORMAT_PCM;
	pcm.nChannels = 1;
	pcm.nSamplesPerSec = rate;
	pcm.wBitsPerSample = 16;
	pcm.nBlockAlign = 2;
	pcm.nAvgBytesPerSec = rate * 2;
	return pcm;
}

// Decodes the recorded audio stream back to PCM through ACM.
bool decode_audio(const std::string &path, const avicheck::Stream &stream, const std::vector<BYTE> &codec,
                  std::vector<std::int16_t> &pcm_out)
{
	std::vector<BYTE> input;
	for (std::size_t i = 0; i < stream.packets.size(); ++i)
	{
		const std::size_t at = input.size();
		input.resize(at + stream.packets[i].size);
		if (stream.packets[i].size && !read_at(path, stream.packets[i].header + 8, &input[at], stream.packets[i].size))
			return false;
	}
	std::vector<BYTE> format(codec);
	WAVEFORMATEX *source = reinterpret_cast<WAVEFORMATEX *>(format.data());
	WAVEFORMATEX pcm = mono_pcm(source->nSamplesPerSec);
	HACMSTREAM decoder = nullptr;
	if (acmStreamOpen(&decoder, nullptr, source, &pcm, nullptr, 0, 0, ACM_STREAMOPENF_NONREALTIME) != MMSYSERR_NOERROR)
		return false;
	std::vector<BYTE> output;
	DWORD offset = 0;
	bool ok = true;
	while (ok && offset < input.size())
	{
		const DWORD amount = DWORD(input.size() - offset);
		DWORD capacity = 0;
		if (acmStreamSize(decoder, amount, &capacity, ACM_STREAMSIZEF_SOURCE) != MMSYSERR_NOERROR || !capacity)
			capacity = amount * 16 + 65536;
		std::vector<BYTE> chunk(capacity);
		ACMSTREAMHEADER header = {};
		header.cbStruct = sizeof(header);
		header.pbSrc = &input[offset];
		header.cbSrcLength = amount;
		header.pbDst = chunk.data();
		header.cbDstLength = capacity;
		ok = acmStreamPrepareHeader(decoder, &header, 0) == MMSYSERR_NOERROR;
		if (!ok)
			break;
		ok = acmStreamConvert(decoder, &header, (offset ? 0 : ACM_STREAMCONVERTF_START) | ACM_STREAMCONVERTF_END) ==
		     MMSYSERR_NOERROR;
		acmStreamUnprepareHeader(decoder, &header, 0);
		output.insert(output.end(), chunk.begin(), chunk.begin() + header.cbDstLengthUsed);
		if (!header.cbSrcLengthUsed)
			break;
		offset += header.cbSrcLengthUsed;
	}
	acmStreamClose(decoder, 0);
	pcm_out.resize(output.size() / 2);
	if (!pcm_out.empty())
		std::memcpy(pcm_out.data(), output.data(), pcm_out.size() * 2);
	return ok && !pcm_out.empty();
}

const unsigned burst_size = 512;

std::int16_t burst_sample(unsigned i)
{
	std::uint32_t random = 7;
	for (unsigned k = 0; k <= i; ++k)
		random = random * 1664525u + 1013904223u;
	return std::int16_t(int(random >> 17) - 16384);
}

// Finds the burst in the decoded audio by cross-correlation; returns -1 when not found.
long find_burst(const std::vector<std::int16_t> &decoded, long expected, long range)
{
	std::vector<std::int16_t> burst(burst_size);
	for (unsigned i = 0; i < burst_size; ++i)
		burst[i] = burst_sample(i);
	double best = 0;
	long position = -1;
	for (long at = std::max(0L, expected - range); at <= expected + range; ++at)
	{
		if (std::size_t(at) + burst_size > decoded.size())
			break;
		double correlation = 0;
		for (unsigned i = 0; i < burst_size; ++i)
			correlation += double(decoded[at + i]) * burst[i];
		if (correlation > best)
		{
			best = correlation;
			position = at;
		}
	}
	return position;
}

// Records silence with a noise burst at the start of frame 60's audio, then
// decodes the stream and checks that the burst plays when frame 60 is shown:
// at (60 + dwStart) frames with dwStart, at (60 + held frames) with frame compensation.
void test_acm_codec(const FoundFormat &codec, bool use_dwstart)
{
	const WAVEFORMATEX *wfx = reinterpret_cast<const WAVEFORMATEX *>(codec.format.data());
	const unsigned rate = wfx->nSamplesPerSec;
	char label[48];
	std::snprintf(label, sizeof(label), "acm-%04x-%s", codec.tag, use_dwstart ? "dwstart" : "hold");
	const std::string test = label;
	std::printf("[%s] %s (%u bytes/s)\n", test.c_str(), codec.name.c_str(), unsigned(wfx->nAvgBytesPerSec));
	const std::string path = path_of("fk_" + test + ".avi");
	FkAviSettings settings;
	settings.useDwStart = use_dwstart;
	FkAviOptions options = test_options();
	options.audioFormat = wfx;
	FkAviRecorder recorder;
	if (recorder.begin(path.c_str(), width, height, ntsc_fps, fps_scale, rate, settings, options) !=
	    FkAviRecorder::BEGIN_STARTED)
	{
		fail(test, "begin failed");
		return;
	}
	const unsigned compensation = recorder.compensationFrames();
	const unsigned held = use_dwstart ? 0 : compensation;
	std::printf("    measured codec delay %u samples -> %u frame(s), %u samples of silence\n",
	            recorder.codecDelaySamples(), compensation, recorder.leadingSilenceSamples());
	Source source(ntsc_fps, fps_scale);
	const std::uint32_t frames = 600, burst_frame = 60;
	std::uint64_t burst_at = 0;
	for (std::uint32_t f = 0; f < frames; ++f)
	{
		const unsigned count = source.samples_for(f, rate);
		std::vector<std::int16_t> audio(count, 0);
		if (f == burst_frame)
		{
			burst_at = source.samples;
			for (unsigned i = 0; i < burst_size && i < count; ++i)
				audio[i] = burst_sample(i);
		}
		source.samples += count;
		if (!recorder.addAudio(audio.data(), count, rate) || !recorder.addVideo(source.frame(f)))
		{
			fail(test, "recording failed at frame " + std::to_string(f));
			break;
		}
	}
	expect(recorder.close(), test, "close failed");
	const avicheck::Report r = avicheck::check(path.c_str());
	print_report(path, r);
	if (report_ok(test, path, r) && r.streams.size() == 2)
	{
		expect(r.streams[1].format_tag == codec.tag, test, "audio format tag mismatch");
		expect(r.streams[1].samples_per_sec == rate, test, "audio sample rate mismatch");
		expect(r.streams[0].start == (use_dwstart ? compensation : 0), test, "video dwStart mismatch");
		expect(r.video_frames() == frames + held, test, "video frame count mismatch");
		vfw_check(test, path, long(r.video_frames()), long(r.streams[0].start), long(r.streams[1].length), held, 0);
		// The audio stream must cover the recorded samples plus the silence.
		const avicheck::Stream &a = r.streams[1];
		const double seconds = double(a.length) * a.scale / a.rate;
		const double recorded = double(source.samples + recorder.leadingSilenceSamples()) / rate;
		// Byte-clock formats (ADPCM) round nAvgBytesPerSec, so allow 1%.
		expect(seconds + recorded * 0.01 + 0.001 >= recorded && seconds < recorded * 1.01 + 0.25, test,
		       "audio duration " + std::to_string(seconds) + " s for " + std::to_string(recorded) + " s of input");

		std::vector<std::int16_t> decoded;
		if (!decode_audio(path, a, codec.format, decoded))
			fail(test, "could not decode the recorded audio");
		else
		{
			const double frame_time = double(fps_scale) / ntsc_fps;
			const double video_time = (burst_frame + r.streams[0].start + held) * frame_time;
			const long expected = long(video_time * rate + 0.5);
			const long found = find_burst(decoded, expected, long(rate / 5));
			if (found < 0)
				fail(test, "burst not found in the decoded audio");
			else
			{
				const double error_ms = (double(found) / rate - video_time) * 1000.0;
				std::printf("    burst decoded at sample %ld, frame %u shown at sample %.1f: A/V offset %+.2f ms "
				            "(uncompensated it would be %+.2f ms)\n", found, burst_frame, video_time * rate, error_ms,
				            (double(found) - double(burst_at) - recorder.leadingSilenceSamples()) * 1000.0 / rate);
				expect(error_ms > -1.0 && error_ms < 1.0, test, "audio and video are more than 1 ms apart");
			}
		}
	}
	remove_file(path);
}

void test_acm()
{
	DWORD max_size = 0;
	if (acmMetrics(nullptr, ACM_METRIC_MAX_SIZE_FORMAT, &max_size) != MMSYSERR_NOERROR || max_size < sizeof(WAVEFORMATEX))
	{
		std::printf("[acm] SKIPPED: no ACM drivers\n");
		return;
	}
	std::vector<FoundFormat> found;
	const DWORD rates[] = {44100, 48000, 32000, 22050, 24000, 16000, 11025, 8000};
	for (std::size_t k = 0; k < sizeof(rates) / sizeof(rates[0]); ++k)
	{
		std::vector<BYTE> buffer(max_size);
		WAVEFORMATEX *wfx = reinterpret_cast<WAVEFORMATEX *>(buffer.data());
		*wfx = mono_pcm(rates[k]);
		ACMFORMATDETAILS details = {};
		details.cbStruct = sizeof(details);
		details.pwfx = wfx;
		details.cbwfx = max_size;
		EnumContext context = {rates[k], &found};
		acmFormatEnum(nullptr, &details, enum_format, DWORD_PTR(&context),
		              ACM_FORMATENUMF_CONVERT | ACM_FORMATENUMF_NSAMPLESPERSEC | ACM_FORMATENUMF_NCHANNELS);
	}
	const WORD wanted[] = {WAVE_FORMAT_MPEGLAYER3, WAVE_FORMAT_IMA_ADPCM, WAVE_FORMAT_ADPCM, WAVE_FORMAT_GSM610};
	unsigned tested = 0;
	for (std::size_t w = 0; w < sizeof(wanted) / sizeof(wanted[0]); ++w)
	{
		bool have = false;
		for (std::size_t i = 0; i < found.size(); ++i)
			if (found[i].tag == wanted[w])
			{
				have = true;
				++tested;
				test_acm_codec(found[i], true);
				test_acm_codec(found[i], false);
			}
		if (!have)
			std::printf("[acm-%04x] SKIPPED: no mono encoder for this format is installed\n", wanted[w]);
	}
	if (!tested)
		std::printf("[acm] SKIPPED: none of MP3, IMA ADPCM, MS ADPCM, GSM 6.10 is installed\n");
}

void test_vcm()
{
	const std::string test = "vcm";
	const DWORD msvc = mmioFOURCC('M', 'S', 'V', 'C');
	HIC probe = ICOpen(ICTYPE_VIDEO, msvc, ICMODE_COMPRESS);
	if (!probe)
	{
		std::printf("[vcm] SKIPPED: Microsoft Video 1 is not installed\n");
		return;
	}
	ICClose(probe);
	std::printf("[%s] Microsoft Video 1 compressed video, OpenDML with small RIFFs\n", test.c_str());
	const std::string path = path_of("fk_vcm.avi");
	FkAviSettings settings;
	settings.acmCompression = false;
	FkAviOptions options = test_options();
	options.videoHandler = msvc;
	options.riffLimit = 1u << 20;
	FkAviRecorder recorder;
	const FkAviRecorder::BeginResult begun =
		recorder.begin(path.c_str(), width, height, ntsc_fps, fps_scale, 44100, settings, options);
	if (begun != FkAviRecorder::BEGIN_STARTED)
	{
		std::printf("[vcm] SKIPPED: Microsoft Video 1 does not accept 24-bit input here\n");
		return;
	}
	Source source(ntsc_fps, fps_scale);
	record(test, recorder, source, 600, 44100);
	expect(recorder.close(), test, "close failed");
	const avicheck::Report r = avicheck::check(path.c_str(), 1u << 20);
	print_report(path, r);
	if (report_ok(test, path, r) && !r.streams.empty())
	{
		unsigned keyframes = 0;
		for (std::size_t i = 0; i < r.streams[0].indexed.size(); ++i)
			keyframes += r.streams[0].indexed[i].keyframe;
		std::printf("    %u keyframes of %u frames\n", keyframes, r.video_frames());
		expect(r.video_frames() == 600, test, "frame count mismatch");
		expect(r.streams[0].handler == msvc || r.streams[0].handler == mmioFOURCC('m', 's', 'v', 'c'), test,
		       "video handler is not MSVC");
		expect(keyframes > 0, test, "no keyframes");
		expect(r.riffs.size() > 2, test, "small RIFF limit did not create AVIX RIFFs");
	}
	remove_file(path);
}
}

int main(int argc, char **argv)
{
	if (argc < 2)
	{
		std::printf("usage: fk_avi_test <output dir> [opendml|split|dwstart|rates|acm|vcm ...]\n");
		return 2;
	}
	out_dir = argv[1];
	const char *keep = std::getenv("FK_AVI_KEEP");
	keep_files = keep && *keep == '1';
	CreateDirectoryA(out_dir.c_str(), nullptr);
	std::vector<std::string> tests;
	for (int i = 2; i < argc; ++i)
		tests.push_back(argv[i]);
	if (tests.empty())
	{
		const char *all[] = {"dwstart", "rates", "acm", "vcm", "split", "opendml"};
		tests.assign(all, all + 6);
	}
	for (std::size_t i = 0; i < tests.size(); ++i)
	{
		const DWORD started = GetTickCount();
		if (tests[i] == "opendml")
			test_opendml();
		else if (tests[i] == "split")
			test_split();
		else if (tests[i] == "dwstart")
			test_dwstart();
		else if (tests[i] == "rates")
			test_rates();
		else if (tests[i] == "acm")
			test_acm();
		else if (tests[i] == "vcm")
			test_vcm();
		else
		{
			std::printf("unknown test %s\n", tests[i].c_str());
			++failures;
			continue;
		}
		std::printf("    (%.1f s)\n", (GetTickCount() - started) / 1000.0);
	}
	std::printf(failures ? "FAILED: %d check(s)\n" : "PASSED\n", failures);
	return failures ? 1 : 0;
}
