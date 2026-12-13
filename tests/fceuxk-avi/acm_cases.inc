// ACM matrix tests, included by fk_avi_test.cpp after decode_audio() and find_burst().

struct CodecFormat
{
	std::vector<BYTE> format;
	std::string name;
	const WAVEFORMATEX *wfx() const { return reinterpret_cast<const WAVEFORMATEX *>(format.data()); }
};

WORD stored_tag(const WAVEFORMATEX *wfx)
{
	if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wfx->cbSize >= 22)
	{
		WORD tag;
		std::memcpy(&tag, reinterpret_cast<const BYTE *>(wfx) + sizeof(WAVEFORMATEX) + 6, sizeof(tag));
		return tag;
	}
	return wfx->wFormatTag;
}

// Samples in one codec frame or block (the granularity of the encoded stream).
unsigned block_samples(const WAVEFORMATEX *wfx)
{
	const WORD tag = stored_tag(wfx);
	if ((tag == WAVE_FORMAT_ADPCM || tag == WAVE_FORMAT_IMA_ADPCM) && wfx->cbSize >= 2)
	{
		WORD n;
		std::memcpy(&n, reinterpret_cast<const BYTE *>(wfx) + sizeof(WAVEFORMATEX), sizeof(n));
		return n;
	}
	if (tag == WAVE_FORMAT_MPEGLAYER3)
		return wfx->nSamplesPerSec >= 32000 ? 1152 : 576;
	if (tag == 0x2000)
		return 1536;
	if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wfx->cbSize >= 22)
	{
		// Samples.wSamplesPerBlock when the union holds more than the valid bit count.
		WORD n;
		std::memcpy(&n, reinterpret_cast<const BYTE *>(wfx) + sizeof(WAVEFORMATEX), sizeof(n));
		if (n > wfx->wBitsPerSample)
			return n;
	}
	const double samples = double(wfx->nBlockAlign) * wfx->nSamplesPerSec / wfx->nAvgBytesPerSec;
	return std::max(1u, unsigned(samples + 0.5));
}

// The codec's own input granularity: the PCM it needs for one output block (acmStreamSize).
unsigned codec_granularity(const WAVEFORMATEX *wfx)
{
	unsigned samples = block_samples(wfx);
	WAVEFORMATEX pcm = mono_pcm(wfx->nSamplesPerSec);
	HACMSTREAM stream = nullptr;
	if (acmStreamOpen(&stream, nullptr, &pcm, const_cast<WAVEFORMATEX *>(wfx), nullptr, 0, 0, ACM_STREAMOPENF_NONREALTIME) ==
	    MMSYSERR_NOERROR)
	{
		DWORD source = 0;
		if (acmStreamSize(stream, wfx->nBlockAlign, &source, ACM_STREAMSIZEF_DESTINATION) == MMSYSERR_NOERROR &&
		    source / 2 > samples && source / 2 <= wfx->nSamplesPerSec / 10)
			samples = source / 2;
		acmStreamClose(stream, 0);
	}
	return samples;
}

BOOL CALLBACK collect_format(HACMDRIVERID id, LPACMFORMATDETAILS details, DWORD_PTR instance, DWORD)
{
	std::vector<CodecFormat> &found = *reinterpret_cast<std::vector<CodecFormat> *>(instance);
	const WAVEFORMATEX *wfx = details->pwfx;
	// 16-bit mono PCM is the recorder's direct path, tested by the other tests.
	if (wfx->wFormatTag == WAVE_FORMAT_PCM && wfx->wBitsPerSample == 16)
		return TRUE;
	CodecFormat f;
	const BYTE *raw = reinterpret_cast<const BYTE *>(wfx);
	f.format.assign(raw, raw + sizeof(WAVEFORMATEX) + (wfx->wFormatTag == WAVE_FORMAT_PCM ? 0 : wfx->cbSize));
	if (wfx->wFormatTag == WAVE_FORMAT_PCM)
		reinterpret_cast<WAVEFORMATEX *>(f.format.data())->cbSize = 0;
	f.name = details->szFormat;
	ACMFORMATTAGDETAILS tag = {};
	tag.cbStruct = sizeof(tag);
	tag.dwFormatTag = wfx->wFormatTag;
	HACMDRIVER driver = nullptr;
	if (acmDriverOpen(&driver, id, 0) == MMSYSERR_NOERROR)
	{
		if (acmFormatTagDetails(driver, &tag, ACM_FORMATTAGDETAILSF_FORMATTAG) == MMSYSERR_NOERROR && tag.szFormatTag[0])
			f.name = std::string(tag.szFormatTag) + ", " + f.name;
		acmDriverClose(driver, 0);
	}
	found.push_back(f);
	return TRUE;
}

// The formats the recorder's selector offers: ACM_FORMATENUMF_CONVERT from mono
// 16-bit PCM at the rate, with the rate and channel count fixed (no resampling,
// no channel conversion).
std::vector<CodecFormat> selector_formats(DWORD rate)
{
	std::vector<CodecFormat> found;
	DWORD max_size = 0;
	if (acmMetrics(nullptr, ACM_METRIC_MAX_SIZE_FORMAT, &max_size) != MMSYSERR_NOERROR || max_size < sizeof(WAVEFORMATEX))
		return found;
	std::vector<BYTE> buffer(max_size);
	WAVEFORMATEX *wfx = reinterpret_cast<WAVEFORMATEX *>(buffer.data());
	*wfx = mono_pcm(rate);
	ACMFORMATDETAILS details = {};
	details.cbStruct = sizeof(details);
	details.pwfx = wfx;
	details.cbwfx = max_size;
	acmFormatEnum(nullptr, &details, collect_format, DWORD_PTR(&found),
	              ACM_FORMATENUMF_CONVERT | ACM_FORMATENUMF_NSAMPLESPERSEC | ACM_FORMATENUMF_NCHANNELS);
	return found;
}

std::vector<std::string> summary;

// Normalized correlation of the decoded audio with the burst at a position (1 = identical shape).
double burst_match(const std::vector<std::int16_t> &decoded, long at)
{
	if (at < 0 || std::size_t(at) + burst_size > decoded.size())
		return 0;
	double c = 0, e1 = 0, e2 = 0;
	for (unsigned i = 0; i < burst_size; ++i)
	{
		const double a = decoded[at + i], b = burst_sample(i);
		c += a * b;
		e1 += a * a;
		e2 += b * b;
	}
	return e1 > 0 ? c / std::sqrt(e1 * e2) : 0;
}

std::string part_path(const std::string &base, unsigned part)
{
	if (part == 1)
		return base;
	return base.substr(0, base.size() - 4) + "_part" + std::to_string(part) + ".avi";
}

// Records `frames` frames of silence with a noise burst at the start of every
// 50th frame's audio (frames 10, 60, ...), then checks every output part:
// structure and headers, sample and frame counts, the AVIFile reader's view,
// the decoded length and that every burst decodes when its frame is shown
// (|error| < 1 ms), following the compensation in fk_avi_recorder.cpp.
void run_acm_case(const CodecFormat &codec, bool opendml, bool use_dwstart, std::uint32_t frames)
{
	const WAVEFORMATEX *wfx = codec.wfx();
	const unsigned rate = wfx->nSamplesPerSec;
	const WORD tag = stored_tag(wfx);
	char label[96];
	std::snprintf(label, sizeof(label), "acm-%04x-%u-%ub-%s-%s", wfx->wFormatTag, rate, unsigned(wfx->nAvgBytesPerSec),
	              opendml ? "odml" : "split", use_dwstart ? "dwstart" : "hold");
	const std::string test = label;
	// FK_AVI_ACM_FILTER limits the cases to labels containing the text.
	const char *filter = std::getenv("FK_AVI_ACM_FILTER");
	if (filter && *filter && test.find(filter) == std::string::npos)
		return;
	const int failures_before = failures;
	std::printf("[%s] %s\n", test.c_str(), codec.name.c_str());
	const std::string path = path_of("fk_" + test + ".avi");
	for (unsigned p = 1; p < 64; ++p)
		DeleteFileA(part_path(path, p).c_str());
	const int w = 64, h = 48;
	const std::uint32_t split_limit = 1u << 20;
	FkAviSettings settings;
	settings.opendml = opendml;
	settings.useDwStart = use_dwstart;
	FkAviOptions options = test_options();
	options.audioFormat = wfx;
	options.splitLimit = split_limit;
	FkAviRecorder recorder;
	if (recorder.begin(path.c_str(), w, h, ntsc_fps, fps_scale, rate, settings, options) != FkAviRecorder::BEGIN_STARTED)
	{
		fail(test, "begin failed (the codec cannot be driven with this format)");
		summary.push_back(test + " FAIL begin");
		return;
	}
	const unsigned D = recorder.codecDelaySamples(), N = recorder.compensationFrames(),
	               S = recorder.leadingSilenceSamples();
	const unsigned held = use_dwstart ? 0 : N;
	std::printf("    delay %u samples (declared %u, measured %u) -> N = %u frame(s), S = %u samples\n", D,
	            recorder.declaredDelaySamples(), recorder.measuredDelaySamples(), N, S);
	Source source(ntsc_fps, fps_scale, w, h);
	std::vector<std::uint64_t> frame_start(frames + 1, 0);
	for (std::uint32_t f = 0; f < frames; ++f)
	{
		const unsigned count = source.samples_for(f, rate);
		std::vector<std::int16_t> audio(count, 0);
		if (f % 50 == 10)
			for (unsigned i = 0; i < burst_size && i < count; ++i)
				audio[i] = burst_sample(i);
		frame_start[f] = source.samples;
		source.samples += count;
		if (!recorder.addAudio(audio.data(), count, rate) || !recorder.addVideo(source.frame(f)))
		{
			fail(test, "recording failed at frame " + std::to_string(f));
			break;
		}
	}
	frame_start[frames] = source.samples;
	const unsigned parts = recorder.partNumber();
	expect(recorder.close(), test, "close failed");
	if (!opendml)
		expect(parts >= 2, test, "classic recording did not split (" + std::to_string(parts) + " part)");
	else
		expect(parts == 1, test, "OpenDML recording used " + std::to_string(parts) + " files");

	const unsigned granularity = codec_granularity(wfx);
	const double frame_time = double(fps_scale) / ntsc_fps;
	double worst_ms = 0;
	unsigned bursts = 0, measured = 0, unclear = 0;
	std::uint64_t total_frames = 0;
	for (unsigned p = 1; p <= parts; ++p)
	{
		const std::string part = part_path(path, p);
		const avicheck::Report r = avicheck::check(part.c_str(), opendml ? AviWriter::default_riff_limit : split_limit);
		print_report(part, r);
		if (!report_ok(test, part, r) || r.streams.size() != 2 || r.video_frames() <= held)
		{
			fail(test, part + " is not a valid two-stream recording");
			continue;
		}
		const avicheck::Stream &v = r.streams[0], &a = r.streams[1];
		expect(a.format_tag == wfx->wFormatTag && a.samples_per_sec == rate && a.channels == 1, test,
		       part + ": audio format tag, rate or channels differ from the selected format");
		expect(a.format.size() == sizeof(WAVEFORMATEX) + (wfx->wFormatTag == WAVE_FORMAT_PCM ? 0 : wfx->cbSize) &&
		       std::memcmp(a.format.data() + 14, codec.format.data() + 14, a.format.size() - 14) == 0 &&
		       std::memcmp(a.format.data(), codec.format.data(), 12) == 0, test,
		       part + ": strf differs from the selected WAVEFORMATEX (other than nBlockAlign)");
		expect(v.start == (use_dwstart ? N : 0), test, part + ": video dwStart " + std::to_string(v.start));
		expect(a.start == 0, test, part + ": audio dwStart is not 0");
		std::uint32_t largest = 0;
		for (std::size_t i = 0; i < a.packets.size(); ++i)
			largest = std::max(largest, a.packets[i].size);
		expect(a.suggested >= largest, test, part + ": audio dwSuggestedBufferSize below the largest packet");
		const bool vbr = tag == WAVE_FORMAT_MPEGLAYER3 || tag == 0x2000;
		if (vbr)
		{
			expect(a.sample_size == 0 && a.scale == granularity && a.rate == rate, test,
			       part + ": packetized audio needs dwSampleSize 0, dwScale = samples per frame, dwRate = sample rate");
			expect(a.length == a.packets.size(), test, part + ": audio dwLength is not the packet count");
			expect(a.block_align >= largest, test, part + ": nBlockAlign below the largest frame");
		}
		else
		{
			expect(a.sample_size == wfx->nBlockAlign && a.block_align == wfx->nBlockAlign, test,
			       part + ": CBR audio needs dwSampleSize = nBlockAlign");
			expect(a.sample_size && a.bytes % a.sample_size == 0 && a.length == a.bytes / a.sample_size, test,
			       part + ": audio dwLength does not match the stored blocks");
		}
		// Every held copy is frame 0 of this part; the part continues the previous one.
		const std::uint32_t first = frame_stamp(part, v.indexed[0]);
		expect(first == total_frames, test, part + " starts at frame " + std::to_string(first) + ", expected " +
		       std::to_string(total_frames));
		for (unsigned i = 0; i < held && i < v.indexed.size(); ++i)
			expect(frame_stamp(part, v.indexed[i]) == first, test, part + ": held frame is not the first picture");
		const std::uint32_t real = r.video_frames() - held;
		vfw_check(test, part, long(r.video_frames()), long(v.start), long(a.length), held, first);
		const double stored_seconds = double(a.length) * a.scale / a.rate;

		std::vector<std::int16_t> decoded;
		if (!decode_audio(part, a, a.format, decoded))
		{
			fail(test, part + ": the recorded audio does not decode through ACM");
			total_frames += real;
			continue;
		}
		// Decoded content ends at S + n + D; the encoder tail adds at most the
		// flush padding (D + 4 blocks) and one block of rounding.
		const std::uint64_t n = frame_start[std::min<std::uint64_t>(first + real, frames)] - frame_start[first];
		const std::uint64_t content_end = S + n + D;
		const std::uint64_t upper = content_end + D + 6ull * granularity;
		std::printf("    decoded %u samples, content ends at %llu (S %u + n %llu + D %u), header duration %.4f s\n",
		            unsigned(decoded.size()), (unsigned long long)content_end, S, (unsigned long long)n, D,
		            stored_seconds);
		expect(decoded.size() >= content_end && decoded.size() <= upper, test,
		       part + ": decoded length " + std::to_string(decoded.size()) + " outside [" + std::to_string(content_end) +
		       ", " + std::to_string(upper) + "]");
		expect(std::fabs(stored_seconds * rate - double(decoded.size())) <= granularity + 0.01 * decoded.size() + 1, test,
		       part + ": header duration does not match the decoded length");
		expect(stored_seconds * rate + 1 >= double(content_end), test,
		       part + ": audio is shorter than its content");
		for (std::uint32_t f = first; f < first + real; ++f)
		{
			// The burst spans burst_size samples; skip bursts that continue into the next part.
			if (f % 50 != 10 || frame_start[f] + burst_size + rate / 50 > frame_start[first + real])
				continue;
			// Frame f is shown at (f - first + held + dwStart) / F seconds of this part.
			const double video_time = (f - first + held + v.start) * frame_time;
			const long expected = long(video_time * rate + 0.5);
			const long found = find_burst(decoded, expected, long(rate / 5));
			++bursts;
			if (found < 0)
			{
				fail(test, part + ": burst of frame " + std::to_string(f) + " not found");
				continue;
			}
			const double error_ms = (double(found) / rate - video_time) * 1000.0;
			// A codec too lossy to keep the burst's shape (lowest AC-3 bitrates) cannot place it.
			if (burst_match(decoded, found) < 0.4)
			{
				++unclear;
				std::printf("    frame %u burst not measurable (normalized correlation %.2f, offset %+.2f ms)\n", f,
				            burst_match(decoded, found), error_ms);
				continue;
			}
			++measured;
			worst_ms = std::fabs(error_ms) > std::fabs(worst_ms) ? error_ms : worst_ms;
			expect(std::fabs(error_ms) < 1.0, test, part + ": frame " + std::to_string(f) + " burst is " +
			       std::to_string(error_ms) + " ms from its frame (normalized correlation " +
			       std::to_string(burst_match(decoded, found)) + " there, " + std::to_string(burst_match(decoded, expected)) +
			       " at the frame time)");
		}
		total_frames += real;
	}
	expect(total_frames == frames, test, "frames across parts " + std::to_string(total_frames));
	std::printf("    %u burst(s) checked, %u measurable, worst A/V offset %+.3f ms\n", bursts, measured, worst_ms);
	expect(measured > 0 && measured * 2 >= bursts, test, "fewer than half of the bursts are measurable in the decoded audio");
	char line[256];
	std::snprintf(line, sizeof(line), "%-44s %s  delay %4u (declared %u, measured %u)  N %u  parts %u  bursts %u/%u  worst %+.3f ms  %s",
	              test.c_str(), failures == failures_before ? "PASS" : "FAIL", D, recorder.declaredDelaySamples(),
	              recorder.measuredDelaySamples(), N, parts, measured, bursts, worst_ms, codec.name.c_str());
	summary.push_back(line);
	for (unsigned p = 1; p <= parts; ++p)
		remove_file(part_path(path, p));
}

const DWORD fceux_rates[] = {11025, 22050, 44100, 48000, 96000};

// Every format tag the selector offers at each FCEUX sound rate (its highest
// bitrate), in OpenDML and classic split mode, with dwStart on and off.
void test_acm()
{
	unsigned tested = 0;
	for (std::size_t k = 0; k < sizeof(fceux_rates) / sizeof(fceux_rates[0]); ++k)
	{
		const std::vector<CodecFormat> all = selector_formats(fceux_rates[k]);
		std::vector<CodecFormat> best;
		for (std::size_t i = 0; i < all.size(); ++i)
		{
			std::size_t j = 0;
			while (j < best.size() && best[j].wfx()->wFormatTag != all[i].wfx()->wFormatTag)
				++j;
			if (j == best.size())
				best.push_back(all[i]);
			else if (all[i].wfx()->nAvgBytesPerSec > best[j].wfx()->nAvgBytesPerSec)
				best[j] = all[i];
		}
		std::printf("[acm] %lu Hz mono: the selector offers %u format(s) in %u tag(s)\n", fceux_rates[k],
		            unsigned(all.size()), unsigned(best.size()));
		for (std::size_t i = 0; i < best.size(); ++i)
			for (int mode = 0; mode < 4; ++mode)
			{
				run_acm_case(best[i], mode < 2, (mode & 1) == 0, mode < 2 ? 400 : 600);
				++tested;
			}
	}
	if (!tested)
		std::printf("[acm] SKIPPED: no ACM encoder accepts mono 16-bit PCM\n");
}

// Every format (all bitrates) the selector offers at 44100 and 48000 Hz,
// OpenDML with dwStart.
void test_acm_all()
{
	const DWORD rates[] = {44100, 48000};
	for (std::size_t k = 0; k < 2; ++k)
	{
		const std::vector<CodecFormat> all = selector_formats(rates[k]);
		for (std::size_t i = 0; i < all.size(); ++i)
			run_acm_case(all[i], true, true, 240);
	}
}

// Rate lock: audio at another rate is refused and covered with silence, so the
// file keeps one rate and its audio matches the video length.
void test_rate_lock()
{
	const std::string test = "rate-lock";
	std::printf("[%s] PAL, 44100 Hz recording, frames 500-999 delivered at 48000 Hz\n", test.c_str());
	const std::string path = path_of("fk_ratelock.avi");
	FkAviSettings settings;
	settings.acmCompression = false;
	FkAviRecorder recorder;
	if (recorder.begin(path.c_str(), 64, 48, pal_fps, fps_scale, 44100, settings, test_options()) !=
	    FkAviRecorder::BEGIN_STARTED)
	{
		fail(test, "begin failed");
		return;
	}
	Source source(pal_fps, fps_scale, 64, 48);
	std::uint64_t refused = 0, accepted = 0;
	for (std::uint32_t f = 0; f < 1500; ++f)
	{
		const unsigned sample_rate = f >= 500 && f < 1000 ? 48000 : 44100;
		const unsigned count = source.samples_for(f, sample_rate);
		const bool added = recorder.addAudio(source.make_audio(count), count, sample_rate);
		expect(added == (sample_rate == 44100), test, "addAudio result at frame " + std::to_string(f));
		(added ? accepted : refused) += count;
		expect(recorder.addVideo(source.frame(f)), test, "addVideo failed at frame " + std::to_string(f));
	}
	expect(recorder.rejectedAudioSamples() == refused, test, "rejected sample count");
	expect(recorder.close(), test, "close failed");
	const avicheck::Report r = avicheck::check(path.c_str());
	print_report(path, r);
	if (report_ok(test, path, r) && r.streams.size() == 2)
	{
		expect(r.streams[1].rate == 88200 && r.streams[1].samples_per_sec == 44100, test, "audio rate is not 44100 Hz");
		// 1500 PAL frames at 44100 Hz, the refused frames as silence.
		Source clock(pal_fps, fps_scale, 64, 48);
		std::uint64_t expected = 0;
		for (std::uint32_t f = 0; f < 1500; ++f)
			expected += clock.samples_for(f, 44100);
		expect(audio_blocks(r) == expected, test, "audio samples " + std::to_string(audio_blocks(r)) + " != " +
		       std::to_string(expected));
		vfw_check(test, path, 1500, 0, long(expected), 0, 0);
		std::printf("    %llu samples accepted, %llu refused, %llu stored\n", (unsigned long long)accepted,
		            (unsigned long long)refused, (unsigned long long)audio_blocks(r));
	}
	remove_file(path);
}
