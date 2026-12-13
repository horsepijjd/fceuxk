/* FCEUXK - Win32 AVI recording session
 *
 * Copyright notice for this file:
 *  Copyright (C) 2026 FCEUXK contributors
 *
 * Follows the recording flow of Snes9x++ win32/AVIOutput.cpp (OpenDML
 * writer, VCM video, ACM audio, codec delay compensation).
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

#include "fk_avi_recorder.h"
#include "fk_avi_acm.h"

#include <algorithm>
#include <cstring>
#include <limits>

#pragma comment(lib, "vfw32.lib")

namespace
{
const DWORD dib_handler = AviTag('D', 'I', 'B', ' ');

std::uint32_t gcd32(std::uint32_t a, std::uint32_t b)
{
	while (b)
	{
		const std::uint32_t t = a % b;
		a = b;
		b = t;
	}
	return a;
}

std::FILE *default_open(const char *path, const char *mode)
{
	return std::fopen(path, mode);
}
}

FkAviRecorder::FkAviRecorder()
	: compressorSelected(false), compressingVideo(false), failed(false), audioRate(0), frameRate(0),
	  frameScale(0), part(0), codecDelay(0), delayFrames(0), leadSilence(0), heldFrames(0),
	  silenceRemainder(0), rejectedSamples(0), declaredDelay(0), measuredDelay(0), recordedTag(0)
{
	std::memset(&bitmap, 0, sizeof(bitmap));
	std::memset(&compressor, 0, sizeof(compressor));
	std::memset(&pcm, 0, sizeof(pcm));
}

FkAviRecorder::~FkAviRecorder()
{
	close();
}

void FkAviRecorder::releaseCodecs()
{
	if (compressingVideo)
		ICSeqCompressFrameEnd(&compressor);
	if (compressorSelected)
		ICCompressorFree(&compressor);
	compressingVideo = false;
	compressorSelected = false;
	std::memset(&compressor, 0, sizeof(compressor));
	encoder.reset();
}

FkAviRecorder::BeginResult FkAviRecorder::begin(const char *path, int width, int height, std::uint32_t rate,
                                                std::uint32_t scale, unsigned sampleRate,
                                                const FkAviSettings &newSettings, const FkAviOptions &newOptions)
{
	close();
	failed = false;
	if (!path || !*path || width < 1 || height < 1 || width > 4096 || height > 4096 || !rate || !scale ||
	    sampleRate > 384000)
		return BEGIN_FAILED;

	settings = newSettings;
	options = newOptions;
	const std::uint32_t divisor = gcd32(rate, scale);
	frameRate = rate / divisor;
	frameScale = scale / divisor;
	audioRate = sampleRate;
	codecDelay = delayFrames = leadSilence = heldFrames = 0;
	declaredDelay = measuredDelay = 0;
	recordedTag = 0;
	silenceRemainder = 0;
	pendingAudio.clear();
	rejectedSamples = 0;

	std::memset(&bitmap, 0, sizeof(bitmap));
	BITMAPINFOHEADER &header = bitmap.bmiHeader;
	header.biSize = sizeof(BITMAPINFOHEADER);
	header.biWidth = width;
	header.biHeight = height; // bottom-up
	header.biPlanes = 1;
	header.biBitCount = 24;
	header.biCompression = BI_RGB;
	header.biSizeImage = DWORD(((width * 3 + 3) & ~3) * height);

	video = AviStream();
	video.handler = dib_handler;
	video.scale = frameScale;
	video.rate = frameRate;
	video.suggested_size = header.biSizeImage;
	const BYTE *raw = reinterpret_cast<const BYTE *>(&header);
	video.format.assign(raw, raw + sizeof(BITMAPINFOHEADER));

	std::memset(&compressor, 0, sizeof(compressor));
	compressor.cbSize = sizeof(compressor);
	if (options.chooseVideoCodec)
	{
		if (!ICCompressorChoose(options.parent, ICMF_CHOOSE_KEYFRAME | ICMF_CHOOSE_DATARATE, &bitmap, nullptr,
		                        &compressor, nullptr))
			return BEGIN_CANCELLED;
		compressorSelected = true;
	}
	else if (options.videoHandler && options.videoHandler != dib_handler)
	{
		compressor.dwFlags = ICMF_COMPVARS_VALID;
		compressor.fccType = ICTYPE_VIDEO;
		compressor.fccHandler = options.videoHandler;
		compressor.lKey = 15;
		compressor.lQ = ICQUALITY_DEFAULT;
		compressor.hic = ICOpen(ICTYPE_VIDEO, options.videoHandler, ICMODE_COMPRESS);
		if (!compressor.hic)
			return BEGIN_FAILED;
		compressorSelected = true;
	}
	if (compressor.hic && compressor.fccHandler && compressor.fccHandler != dib_handler)
	{
		const LRESULT size = ICCompressGetFormatSize(compressor.hic, &bitmap);
		if (size < LRESULT(sizeof(BITMAPINFOHEADER)) || size > 1024 * 1024)
		{
			releaseCodecs();
			return BEGIN_FAILED;
		}
		video.format.assign(size_t(size), 0);
		BITMAPINFO *compressed = reinterpret_cast<BITMAPINFO *>(video.format.data());
		if (ICCompressGetFormat(compressor.hic, &bitmap, compressed) != ICERR_OK ||
		    !ICSeqCompressFrameStart(&compressor, &bitmap))
		{
			releaseCodecs();
			return BEGIN_FAILED;
		}
		compressingVideo = true;
		video.handler = compressor.fccHandler;
		video.suggested_size = DWORD(ICCompressGetSize(compressor.hic, &bitmap, compressed));
		if (!video.suggested_size)
			video.suggested_size = header.biSizeImage;
	}

	if (audioRate)
	{
		pcm.wFormatTag = WAVE_FORMAT_PCM;
		pcm.nChannels = 1;
		pcm.nSamplesPerSec = audioRate;
		pcm.wBitsPerSample = 16;
		pcm.nBlockAlign = 2;
		pcm.nAvgBytesPerSec = audioRate * 2;
		pcm.cbSize = 0;
		encoder.reset(new AviAcmEncoder());
		bool opened = false;
		if (!settings.acmCompression)
			opened = encoder->use_pcm(pcm);
		else if (options.audioFormat)
		{
			const WAVEFORMATEX &preset = *options.audioFormat;
			const size_t extra = preset.wFormatTag == WAVE_FORMAT_PCM ? 0 : preset.cbSize;
			std::vector<BYTE> copy(sizeof(WAVEFORMATEX) + extra);
			std::memcpy(copy.data(), &preset, copy.size());
			WAVEFORMATEX *selected = reinterpret_cast<WAVEFORMATEX *>(copy.data());
			selected->cbSize = WORD(extra);
			opened = encoder->use_format(pcm, *selected);
		}
		else
		{
			const MMRESULT choice = encoder->choose(pcm, options.parent);
			if (choice == ACMERR_CANCELED)
			{
				releaseCodecs();
				return BEGIN_CANCELLED;
			}
			opened = choice == MMSYSERR_NOERROR;
		}
		if (!opened)
		{
			releaseCodecs();
			return BEGIN_FAILED;
		}

		// Codec delay compensation.
		//
		// Delay value D (samples at the recording rate R, which is also the codec's
		// rate: audio is never resampled): VirtualDub's source, the nCodecDelay field
		// of MPEGLAYER3WAVEFORMAT (VirtualDub2 src/VirtualDub/source/Dub.cpp,
		// Dubber::InitAudioConversionChain(), commit 942a73a). VirtualDub reads no
		// delay from any other ACM format. When the format declares none (every ACM
		// format except MP3, and the Fraunhofer MP3 encoders here write 0), D is the
		// delay measured by encoding a noise marker and decoding it through ACM
		// (AviAcmEncoder::delay_samples()).
		//
		// VirtualDub itself writes dwStart = 0 and drops the first D input samples
		// in AVI output; FCEUXK keeps every sample and moves the video instead, in
		// whole frames of the video clock F = frameRate / frameScale:
		//   N = ceil(D * F / R)            frames (delayFrames)
		//   S = N * R / F - D              samples of silence before the first
		//                                  sample (leadSilence, floor)
		// Decoded sample 0 then plays at (S + D) / R = N / F seconds, which is
		// when video frame 0 is shown: with "Use dwStart" the video stream's
		// dwStart = N (in video frames, dwScale/dwRate = 1/F); without it the
		// first picture is stored N extra times and dwStart stays 0. The audio
		// stream's dwStart is always 0. The residual error is below 1 / R
		// (the floor in S). Each classic AVI part restarts the codec and gets the
		// same N and S.
		declaredDelay = encoder->declared_delay_samples();
		measuredDelay = encoder->measured_delay_samples();
		recordedTag = encoder->tag();
		codecDelay = options.codecDelayOverride >= 0 ? unsigned(options.codecDelayOverride) : encoder->delay_samples();
		if (codecDelay)
		{
			const std::uint64_t clock = std::uint64_t(audioRate) * frameScale;
			delayFrames = unsigned((std::uint64_t(codecDelay) * frameRate + clock - 1) / clock);
			leadSilence = unsigned(std::uint64_t(delayFrames) * clock / frameRate - codecDelay);
			if (settings.useDwStart)
				video.start = delayFrames;
		}
	}

	basePath = path;
	part = 1;
	if (!openPart())
	{
		releaseCodecs();
		return BEGIN_FAILED;
	}
	return BEGIN_STARTED;
}

bool FkAviRecorder::openPart()
{
	std::string target = basePath;
	if (part > 1)
	{
		const std::string::size_type slash = target.find_last_of("/\\");
		const std::string::size_type dot = target.find_last_of('.');
		const std::string::size_type at = dot != std::string::npos && (slash == std::string::npos || dot > slash) ?
		                                  dot : target.size();
		char suffix[32];
		std::snprintf(suffix, sizeof(suffix), "_part%u", part);
		target.insert(at, suffix);
	}
	currentPath = target;
	std::FILE *(*opener)(const char *, const char *) = options.openFile ? options.openFile : default_open;
	const std::uint32_t limit = settings.opendml ?
	                            (options.riffLimit ? options.riffLimit : AviWriter::default_riff_limit) :
	                            (options.splitLimit ? options.splitLimit : AviWriter::classic_limit);
	if (!writer.open(opener(target.c_str(), "wb"), bitmap.bmiHeader.biWidth, bitmap.bmiHeader.biHeight, video,
	                 encoder ? &encoder->format() : nullptr, limit, settings.opendml))
	{
		failed = true;
		return false;
	}
	heldFrames = settings.useDwStart ? 0 : delayFrames;
	if (encoder && leadSilence)
	{
		const std::vector<BYTE> silence(std::size_t(leadSilence) * pcm.nBlockAlign, 0);
		if (!encoder->append(silence.data(), silence.size(), writer))
		{
			failed = true;
			return false;
		}
	}
	return true;
}

bool FkAviRecorder::nextPart()
{
	const bool audioDone = !encoder || encoder->finish(writer);
	const bool closed = writer.close();
	if (!audioDone || !closed || (encoder && !encoder->restart()))
		return false;
	if (compressingVideo)
	{
		ICSeqCompressFrameEnd(&compressor);
		compressingVideo = ICSeqCompressFrameStart(&compressor, &bitmap) != FALSE;
		if (!compressingVideo)
			return false;
	}
	++part;
	return openPart();
}

bool FkAviRecorder::writePicture(const void *dib)
{
	if (!compressingVideo)
		return writer.video(dib, bitmap.bmiHeader.biSizeImage, true);
	LONG size = 0;
	BOOL keyframe = FALSE;
	const void *bytes = ICSeqCompressFrame(&compressor, 0, const_cast<void *>(dib), &keyframe, &size);
	return bytes && size >= 0 && writer.video(bytes, std::uint32_t(size), size > 0 && keyframe != FALSE);
}

bool FkAviRecorder::flushAudio()
{
	if (!encoder || pendingAudio.empty())
		return true;
	const bool written = encoder->append(pendingAudio.data(), pendingAudio.size() * sizeof(std::int16_t), writer);
	pendingAudio.clear();
	return written;
}

bool FkAviRecorder::addVideo(const void *dib)
{
	if (!writer.is_open() || failed || !dib)
		return false;

	// Samples one video frame covers, carrying the remainder between frames.
	unsigned frameSamples = 0;
	if (encoder)
	{
		const std::uint64_t clock = std::uint64_t(audioRate) * frameScale + silenceRemainder;
		frameSamples = unsigned(clock / frameRate);
		silenceRemainder = clock % frameRate;
	}

	if (!settings.opendml)
	{
		const std::uint64_t next = std::uint64_t(video.suggested_size + 9) * (heldFrames + 1) +
		                           std::max<std::size_t>(pendingAudio.size(), frameSamples) * 2 + 4096 +
		                           (encoder ? encoder->flush_bound() : 0);
		if (writer.legacy_split_due(std::uint32_t(std::min<std::uint64_t>(next, 0x7fffffff))) && !nextPart())
		{
			failed = true;
			return false;
		}
	}

	const unsigned copies = heldFrames + 1;
	heldFrames = 0;
	for (unsigned i = 0; i < copies; ++i)
	{
		if (!writePicture(dib))
		{
			failed = true;
			return false;
		}
	}

	// Emulation produced no sound for this frame (sound off, muted turbo):
	// keep the audio clock running with silence.
	if (encoder && pendingAudio.empty())
		pendingAudio.assign(frameSamples, 0);
	if (!flushAudio())
	{
		failed = true;
		return false;
	}
	return true;
}

bool FkAviRecorder::addAudio(const std::int16_t *samples, unsigned count, unsigned sourceRate)
{
	if (!writer.is_open() || failed)
		return false;
	if (!encoder || !count || !samples)
		return true;
	// The sound rate is locked while recording (FCEUI_Sound refuses changes), and
	// audio is never resampled: samples at another rate are dropped and the
	// frame is covered with silence by addVideo().
	if (sourceRate && sourceRate != audioRate)
	{
		rejectedSamples += count;
		return false;
	}
	// Bound the buffer if video stops arriving (about 10 seconds).
	if (pendingAudio.size() > std::size_t(audioRate) * 10)
		return true;
	pendingAudio.insert(pendingAudio.end(), samples, samples + count);
	return true;
}

bool FkAviRecorder::close()
{
	if (!writer.is_open())
	{
		releaseCodecs();
		return !failed;
	}
	bool ok = !failed;
	if (ok)
		ok = flushAudio();
	if (ok && encoder)
		ok = encoder->finish(writer);
	ok = writer.close() && ok;
	releaseCodecs();
	pendingAudio.clear();
	failed = !ok;
	return ok;
}
