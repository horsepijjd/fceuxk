// FCEUXK AVI structure checker.
//
// Usage: fk_avi_check.exe <file.avi> [...]
// Validates the RIFF/AVIX structure, idx1, OpenDML super and standard indexes
// and the stream headers of recordings (see avi_check.h) and prints a summary.
// Exit code 0 when every file is valid.

#include <cstdio>

#include "avi_check.h"

int main(int argc, char **argv)
{
	if (argc < 2)
	{
		std::printf("usage: fk_avi_check <file.avi> [...]\n");
		return 2;
	}
	int bad = 0;
	for (int i = 1; i < argc; ++i)
	{
		const avicheck::Report r = avicheck::check(argv[i]);
		std::printf("%s: %llu bytes, %u RIFF(s), %s\n", argv[i], (unsigned long long)r.file_size,
		            unsigned(r.riffs.size()), r.opendml ? "OpenDML" : "AVI 1.0");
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
		}
		for (std::size_t e = 0; e < r.errors.size(); ++e)
			std::printf("  ERROR: %s\n", r.errors[e].c_str());
		std::printf("  %s\n", r.ok() ? "valid" : "INVALID");
		bad += !r.ok();
	}
	return bad ? 1 : 0;
}
