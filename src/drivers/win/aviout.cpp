#include "common.h"
#include "fceu.h"
#include "fk_avi.h"
#include "fk_avi_recorder.h"
#include "fk_avi_acm.h"

#include <cstdlib>

#include <vector>

#define VIDEO_WIDTH		256

//adelikat: TODO - perhaps put this in AVIFile
bool enableHUDrecording = false;
bool disableMovieMessages = false;
int AVICapture; //This initiates AVI capture mode with a frame number, on that frame number the AVI will stop, FCEUX will close, and a special return value will be set.  The intent is for this to be used in commandline 

// FCEUXK: recordings go through FkAviRecorder (OpenDML or classic split AVI,
// VCM video, PCM or ACM audio with codec delay compensation).
static FkAviRecorder* avi_recorder = NULL;
static int avi_start_scanline;
static int avi_end_scanline;
static std::vector<uint8> avi_convert_buffer;

//converts to 24bpp
static void do_video_conversion(const unsigned char* buffer)
{
	const unsigned char* mybuffer = buffer;

	buffer += avi_start_scanline * VIDEO_WIDTH;

	for(int y=avi_start_scanline; y<avi_end_scanline; ++y)
	{
		uint8* pix = &avi_convert_buffer[(avi_end_scanline-1-y)*VIDEO_WIDTH*3];
		const uint8* prevbuf = buffer;

		for(int x=0; x<VIDEO_WIDTH; ++x)
		{
			u32 color = ModernDeemphColorMap(buffer,mybuffer,1);
			*pix++=(color>>0x00)&0xFF;
			*pix++=(color>>0x08)&0xFF;
			*pix++=(color>>0x10)&0xFF;
			buffer++;
		}

		buffer = prevbuf + VIDEO_WIDTH;
	}
}

static void avi_stop(const char* message)
{
	if(!avi_recorder)
		return;
	const bool closed = avi_recorder->close();
	delete avi_recorder;
	avi_recorder = NULL;
	FCEU_DispMessage(closed ? message : "AVI recording failed: the file could not be written.",0);
}

//------------------------------------
//
// Interface implementation
//
//------------------------------------

int FCEUI_AviBegin(const char* fname)
{
	FCEUI_AviEnd();

	int start_scanline, end_scanline;
	FCEUI_GetCurrentVidSystem(&start_scanline, &end_scanline);
	end_scanline++;
	if(!fname || end_scanline <= start_scanline)
		return 0;

	avi_start_scanline = start_scanline;
	avi_end_scanline = end_scanline;
	avi_convert_buffer.assign(VIDEO_WIDTH*(end_scanline-start_scanline)*3, 0);

	FkAviSettings settings;
	settings.opendml = fkAviOpenDML;
	settings.acmCompression = fkAviAcmCompression;
	settings.useDwStart = fkAviUseDwStart;

	FkAviOptions options;
	options.parent = hAppWnd;
	options.chooseVideoCodec = true;
	options.openFile = FCEUD_UTF8fopen;

	//mbg 8/10/08 - if there is no sound when recording starts, then dont open the audio stream
	const unsigned audio_rate = FSettings.SndRate > 0 ? unsigned(FSettings.SndRate) : 0;

	// FCEUXK test hooks for scripted end-to-end checks (tests/fceuxk-avi/e2e-fceux.ps1):
	//   FCEUXK_AVI_TEST_ACM_DRIVER  an .acm file installed for this process only, for
	//                               codecs that are not installed system-wide
	//   FCEUXK_AVI_TEST_AUDIO_TAG   hexadecimal format tag: with ACM compression on, record
	//                               with the highest-bitrate format of that tag for the
	//                               current sound rate instead of showing the selector
	static bool test_driver_added = false;
	char test_value[MAX_PATH];
	DWORD test_length = GetEnvironmentVariableA("FCEUXK_AVI_TEST_ACM_DRIVER", test_value, sizeof(test_value));
	if(!test_driver_added && test_length && test_length < sizeof(test_value))
		test_driver_added = AviAcmAddLocalDriver(test_value);
	std::vector<BYTE> test_format;
	test_length = GetEnvironmentVariableA("FCEUXK_AVI_TEST_AUDIO_TAG", test_value, sizeof(test_value));
	if(audio_rate && settings.acmCompression && test_length && test_length < sizeof(test_value))
	{
		WAVEFORMATEX pcm = {};
		pcm.wFormatTag = WAVE_FORMAT_PCM;
		pcm.nChannels = 1;
		pcm.nSamplesPerSec = audio_rate;
		pcm.wBitsPerSample = 16;
		pcm.nBlockAlign = 2;
		pcm.nAvgBytesPerSec = audio_rate * 2;
		if(!AviAcmFindFormat(pcm, WORD(strtoul(test_value, NULL, 16)), test_format))
		{
			FCEUD_PrintError("FCEUXK_AVI_TEST_AUDIO_TAG: no ACM format with this tag encodes the current sound rate.");
			return 0;
		}
		options.audioFormat = reinterpret_cast<const WAVEFORMATEX*>(&test_format[0]);
	}

	// FCEUI_GetDesiredFPS() is fixed point with 24 fractional bits.
	avi_recorder = new FkAviRecorder();
	const FkAviRecorder::BeginResult result = avi_recorder->begin(fname, VIDEO_WIDTH, end_scanline-start_scanline,
		uint32(FCEUI_GetDesiredFPS()), 1u << 24, audio_rate, settings, options);
	if(result != FkAviRecorder::BEGIN_STARTED)
	{
		delete avi_recorder;
		avi_recorder = NULL;
		if(result == FkAviRecorder::BEGIN_FAILED)
			FCEUD_PrintError("Error writing AVI file");
		return 0;
	}

	FCEU_DispMessage("AVI recording started.",0);
	return 1;
}

void FCEUI_AviVideoUpdate(const unsigned char* buffer)
{
	if(!avi_recorder)
		return;

	do_video_conversion(buffer);
	if(!avi_recorder->addVideo(&avi_convert_buffer[0]))
		avi_stop("AVI recording ended.");
}

void FCEUI_AviSoundUpdate(void* soundData, int soundLen)
{
	if(!avi_recorder || !soundData || soundLen <= 0)
		return;
	avi_recorder->addAudio((const int16*)soundData, unsigned(soundLen), unsigned(FSettings.SndRate));
}

void FCEUI_AviEnd()
{
	avi_stop("AVI recording ended.");
}

bool FCEUI_AviIsRecording()
{
	return avi_recorder != NULL;
}

bool FCEUI_AviEnableHUDrecording()
{
	return enableHUDrecording;
}
void FCEUI_SetAviEnableHUDrecording(bool enable)
{
	enableHUDrecording = enable;
}
bool FCEUI_AviDisableMovieMessages()
{
	return disableMovieMessages;
}
void FCEUI_SetAviDisableMovieMessages(bool disable)
{
	disableMovieMessages = disable;
}
