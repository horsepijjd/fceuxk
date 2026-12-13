/* FCEUXK - Win32 AVI recording session
 *
 * Copyright notice for this file:
 *  Copyright (C) 2026 FCEUXK contributors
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

#ifndef FK_AVI_RECORDER_H
#define FK_AVI_RECORDER_H

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmreg.h>
#include <vfw.h>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "fk_avi_writer.h"

class AviAcmEncoder;

// Options from the Advanced AVI Options dialog.
struct FkAviSettings
{
	bool opendml;        // one OpenDML file; off = classic AVI split into name_part2.avi, ...
	bool acmCompression; // show the ACM codec selector; off = PCM
	bool useDwStart;     // codec delay via the video stream start time; off = hold the first frame
	FkAviSettings() : opendml(true), acmCompression(true), useDwStart(true) {}
};

struct FkAviOptions
{
	HWND parent;
	// Show the VCM compressor dialog. When false, videoHandler selects the codec.
	bool chooseVideoCodec;
	// VCM codec FourCC used without the dialog (tests). 0 stores uncompressed video.
	DWORD videoHandler;
	// With ACM compression on, use this format instead of showing the selector.
	// The cbSize extra bytes must follow the structure.
	const WAVEFORMATEX *audioFormat;
	// Opens output files. Defaults to fopen.
	std::FILE *(*openFile)(const char *path, const char *mode);
	// Size limits, 0 for the defaults (1 GiB OpenDML RIFFs, 2000 MiB classic files).
	std::uint32_t riffLimit;
	std::uint32_t splitLimit;
	// Test hook: replaces the measured codec delay in samples when >= 0.
	int codecDelayOverride;
	FkAviOptions() : parent(nullptr), chooseVideoCodec(true), videoHandler(0), audioFormat(nullptr), openFile(nullptr),
	                 riffLimit(0), splitLimit(0), codecDelayOverride(-1) {}
};

// Records 24-bit bottom-up DIB frames and mono 16-bit PCM into AVI files.
//
// Audio passed to addAudio() is held until the next video frame and written
// after it, so each file part starts with matching audio and video.
class FkAviRecorder
{
public:
	enum BeginResult { BEGIN_FAILED, BEGIN_CANCELLED, BEGIN_STARTED };

	FkAviRecorder();
	~FkAviRecorder();

	// rate/scale is the frame rate in frames per second (rate / scale).
	// audioRate 0 records no audio stream.
	BeginResult begin(const char *path, int width, int height, std::uint32_t rate, std::uint32_t scale,
	                  unsigned audioRate, const FkAviSettings &settings, const FkAviOptions &options);
	bool addVideo(const void *dib);
	// Mono 16-bit samples at the recording's rate. Samples at another sourceRate are
	// dropped (returns false): the rate is locked while recording and never resampled.
	bool addAudio(const std::int16_t *samples, unsigned count, unsigned sourceRate);
	bool close();

	bool isOpen() const { return writer.is_open(); }
	bool hasFailed() const { return failed; }
	unsigned partNumber() const { return part; }
	const std::string &partPath() const { return currentPath; }
	unsigned codecDelaySamples() const { return codecDelay; }
	// Whole video frames used to cover the codec delay (dwStart or held frames).
	unsigned compensationFrames() const { return delayFrames; }
	unsigned leadingSilenceSamples() const { return leadSilence; }
	// Delay declared by the audio format (MP3 nCodecDelay, VirtualDub's source) and the
	// delay measured by the ACM round trip; codecDelaySamples() is the one used.
	unsigned declaredDelaySamples() const { return declaredDelay; }
	unsigned measuredDelaySamples() const { return measuredDelay; }
	// Format tag of the recorded audio (SubFormat tag for WAVE_FORMAT_EXTENSIBLE), 0 without audio.
	WORD audioTag() const { return recordedTag; }
	std::uint64_t rejectedAudioSamples() const { return rejectedSamples; }

private:
	FkAviRecorder(const FkAviRecorder &);
	FkAviRecorder &operator=(const FkAviRecorder &);

	bool openPart();
	bool nextPart();
	bool writePicture(const void *dib);
	bool flushAudio();
	void releaseCodecs();

	AviWriter writer;
	std::unique_ptr<AviAcmEncoder> encoder;
	FkAviSettings settings;
	FkAviOptions options;
	BITMAPINFO bitmap;
	COMPVARS compressor;
	bool compressorSelected;
	bool compressingVideo;
	bool failed;
	AviStream video;
	WAVEFORMATEX pcm;
	unsigned audioRate;
	std::uint32_t frameRate;
	std::uint32_t frameScale;
	std::string basePath;
	std::string currentPath;
	unsigned part;
	unsigned codecDelay;
	unsigned delayFrames;
	unsigned leadSilence;
	unsigned heldFrames;      // copies of the next picture still owed for frame compensation
	std::uint64_t silenceRemainder; // audio clock remainder between video frames
	std::vector<std::int16_t> pendingAudio;
	std::uint64_t rejectedSamples; // samples dropped because they came at another rate
	unsigned declaredDelay;
	unsigned measuredDelay;
	WORD recordedTag;
};

#endif
