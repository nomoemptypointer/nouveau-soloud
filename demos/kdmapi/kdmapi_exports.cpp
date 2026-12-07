/*
SoLoud audio engine - KDMAPI synth demo

Exports the KDMAPI (Keppy's Direct MIDI API) entry points and synthesizes the
incoming MIDI with SoLoud's MidiSynth audio source (see include/soloud_midi.h)
playing a SoundFont 2 file.

This makes the built DLL usable as a synth DLL for KDMAPI applications
(OmniMIDI, Keppy's Synthesizer, and anything else that loads a KDMAPI synth).

The soundfont is located in this order:
  1. the path (or soundfont list file) passed to LoadCustomSoundFontsList
  2. the SOLOUD_SF2 environment variable
  3. gm.sf2 next to the DLL

If none of those loads, InitializeKDMAPIStream returns 0.

This software is provided 'as-is', without any express or implied
warranty. In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

   1. The origin of this software must not be misrepresented; you must not
   claim that you wrote the original software. If you use this software
   in a product, an acknowledgment in the product documentation would be
   appreciated but is not required.

   2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.

   3. This notice may not be removed or altered from any source
   distribution.
*/

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "soloud.h"
#include "soloud_midi.h"
#include "soloud_soundfont.h"

#define KDMAPI_API extern "C" __declspec(dllexport)

// WASAPI is the default backend: it is event driven, so it does not rely on the
// winmm scheme of queueing two waveOut buffers, which is where the dropouts
// came from. WASAPI also runs at the device's mixing rate rather than at the
// requested one, so the synth is retuned to getBackendSamplerate() after init.
static const unsigned int KDMAPI_SAMPLERATE = 48000;
// WASAPI works in samples of buffer duration (2048 is ~43 ms at 48 kHz).
static const unsigned int KDMAPI_WASAPI_BUFFERSIZE = 2048;
// winmm queues 2 buffers of this size (~170 ms each at 48 kHz).
static const unsigned int KDMAPI_WINMM_BUFFERSIZE = 8192;
static const unsigned int KDMAPI_CHANNELS = 2;

static void debugLog(const char *aFormat, ...)
{
	char text[512];
	va_list args;
	va_start(args, aFormat);
	_vsnprintf(text, sizeof(text), aFormat, args);
	va_end(args);
	OutputDebugStringA(text);
}

static unsigned int envNumber(const char *aName, unsigned int aDefault, unsigned int aMin, unsigned int aMax)
{
	const char *env = getenv(aName);
	if (env && env[0])
	{
		int value = atoi(env);
		if (value >= (int)aMin && value <= (int)aMax)
			return (unsigned int)value;
	}
	return aDefault;
}

static unsigned int streamBufferSize(bool aWasapi)
{
	return envNumber("SOLOUD_KDMAPI_BUFFERSIZE",
		aWasapi ? KDMAPI_WASAPI_BUFFERSIZE : KDMAPI_WINMM_BUFFERSIZE, 256, 65536);
}

// SOLOUD_KDMAPI_BACKEND=wasapi|winmm|auto, wasapi by default.
static unsigned int streamBackend()
{
	const char *env = getenv("SOLOUD_KDMAPI_BACKEND");
	if (env && env[0])
	{
		if (_stricmp(env, "auto") == 0) return SoLoud::Soloud::AUTO;
		if (_stricmp(env, "winmm") == 0) return SoLoud::Soloud::WINMM;
	}
	return SoLoud::Soloud::WASAPI;
}

// SOLOUD_KDMAPI_VOICE_POLICY=skip|oldest|quietest.
// Releases the oldest voice by default instead of dropping notes when all
// voices are busy.
static int streamVoicePolicy()
{
	const char *env = getenv("SOLOUD_KDMAPI_VOICE_POLICY");
	if (env && env[0])
	{
		if (_stricmp(env, "skip") == 0) return SoLoud::VOICE_POLICY_SKIP;
		if (_stricmp(env, "quietest") == 0) return SoLoud::VOICE_POLICY_STEAL_QUIETEST;
	}
	return SoLoud::VOICE_POLICY_STEAL_OLDEST;
}

static SoLoud::Soloud gSoloud;
static SoLoud::MidiSynth gSynth;
static SoLoud::SoundFont gSoundFont;
static volatile LONG gInitialized = 0;
static char gSoundFontPath[MAX_PATH * 4] = { 0 };

// ----------------------------------------------------------------------
// Soundfont lookup
// ----------------------------------------------------------------------

static bool fileExists(const char *aPath)
{
	DWORD attributes = GetFileAttributesA(aPath);
	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static void moduleDirectory(char *aBuffer, int aBufferSize)
{
	aBuffer[0] = 0;
	HMODULE module = 0;
	if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		(LPCSTR)&moduleDirectory, &module))
		return;

	char path[MAX_PATH] = { 0 };
	if (GetModuleFileNameA(module, path, MAX_PATH) == 0)
		return;

	char *lastSlash = strrchr(path, '\\');
	if (lastSlash)
		*lastSlash = 0;
	strncpy(aBuffer, path, aBufferSize - 1);
	aBuffer[aBufferSize - 1] = 0;
}

static bool loadSoundFont(const char *aPath)
{
	if (!fileExists(aPath))
		return false;

	if (gSoundFont.load(aPath) != SoLoud::SO_NO_ERROR || !gSoundFont.loaded())
		return false;

	if (gSynth.getInstance())
		gSynth.setSoundFont(&gSoundFont);
	return true;
}

static void joinPath(char *aDst, int aDstSize, const char *aDirectory, const char *aName)
{
	if (aName[0] == '\\' || (aName[0] != 0 && aName[1] == ':'))
	{
		strncpy(aDst, aName, aDstSize - 1);
		aDst[aDstSize - 1] = 0;
		return;
	}
	_snprintf(aDst, aDstSize, "%s\\%s", aDirectory, aName);
	aDst[aDstSize - 1] = 0;
}

// A KDMAPI host may hand over a single .sf2, or a text file listing soundfonts
// (one path per line, optionally with comments). Try both.
static bool loadSoundFontList(const char *aPath)
{
	if (!fileExists(aPath))
		return false;

	FILE *f = fopen(aPath, "rb");
	if (!f)
		return false;

	unsigned char header[4] = { 0, 0, 0, 0 };
	size_t got = fread(header, 1, 4, f);
	fclose(f);

	if (got == 4 && memcmp(header, "RIFF", 4) == 0)
		return loadSoundFont(aPath);

	char directory[MAX_PATH] = { 0 };
	strncpy(directory, aPath, MAX_PATH - 1);
	char *lastSlash = strrchr(directory, '\\');
	if (lastSlash)
		*lastSlash = 0;
	else
		directory[0] = 0;

	f = fopen(aPath, "rb");
	if (!f)
		return false;

	char line[1024];
	while (fgets(line, sizeof(line), f))
	{
		char *start = line;
		while (*start == ' ' || *start == '\t')
			start++;
		if (*start == 0 || *start == ';' || *start == '#' || *start == '\r' || *start == '\n')
			continue;

		char *end = start + strlen(start);
		while (end > start && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ' || end[-1] == '\t'))
			*--end = 0;

		char resolved[MAX_PATH * 2] = { 0 };
		joinPath(resolved, sizeof(resolved), directory, start);
		if (loadSoundFont(resolved))
		{
			fclose(f);
			return true;
		}
	}

	fclose(f);
	return false;
}

static bool resolveSoundFont()
{
	if (gSoundFont.loaded())
		return true;

	if (gSoundFontPath[0] && loadSoundFontList(gSoundFontPath))
		return true;

	const char *env = getenv("SOLOUD_SF2");
	if (env && env[0] && loadSoundFontList(env))
		return true;

	char directory[MAX_PATH] = { 0 };
	moduleDirectory(directory, MAX_PATH);

	char candidate[MAX_PATH * 2] = { 0 };
	joinPath(candidate, sizeof(candidate), directory, "gm.sf2");
	if (loadSoundFont(candidate))
		return true;

	joinPath(candidate, sizeof(candidate), directory, "soundfont.sf2");
	return loadSoundFont(candidate);
}

// ----------------------------------------------------------------------
// Stream lifecycle
// ----------------------------------------------------------------------

static int initializeStream()
{
	if (InterlockedCompareExchange(&gInitialized, 1, 0) != 0)
		return 1; // already running

	if (!resolveSoundFont())
	{
		InterlockedExchange(&gInitialized, 0);
		return 0;
	}

	unsigned int backend = streamBackend();
	SoLoud::result res = gSoloud.init(SoLoud::Soloud::CLIP_ROUNDOFF, backend,
		KDMAPI_SAMPLERATE, streamBufferSize(backend == SoLoud::Soloud::WASAPI), KDMAPI_CHANNELS);
	if (res != SoLoud::SO_NO_ERROR && backend != SoLoud::Soloud::AUTO)
	{
		// The chosen backend may not be compiled in (or has no device); use
		// whatever this build provides instead of failing outright.
		res = gSoloud.init(SoLoud::Soloud::CLIP_ROUNDOFF, SoLoud::Soloud::AUTO,
			KDMAPI_SAMPLERATE, streamBufferSize(false), KDMAPI_CHANNELS);
	}
	if (res != SoLoud::SO_NO_ERROR)
	{
		debugLog("SoLoud KDMAPI: audio backend initialization failed\n");
		InterlockedExchange(&gInitialized, 0);
		return 0;
	}

	// WASAPI decides the real samplerate; make the synth follow it.
	gSynth.setSamplerate((float)gSoloud.getBackendSamplerate());
	gSynth.setVoicePolicy(streamVoicePolicy());
	gSynth.setSoundFont(&gSoundFont);
	gSoloud.play(gSynth);
	gSoloud.setGlobalVolume(1.0f);
	debugLog("SoLoud KDMAPI: backend %s, %u Hz, buffer %u samples, policy %d\n",
		gSoloud.getBackendString(), gSoloud.getBackendSamplerate(),
		gSoloud.getBackendBufferSize(), gSynth.getVoicePolicy());
	return 1;
}

static void terminateStream()
{
	if (InterlockedCompareExchange(&gInitialized, 0, 0) == 0)
		return;

	// Drop notes, then tear the backend down. Soloud::deinit() destroys the
	// audio source instances, so the synth must forget its instance too.
	gSynth.allNotesOff(true);
	gSoloud.deinit();
	gSynth.detachInstance();
	InterlockedExchange(&gInitialized, 0);
}

static void sendPackedMessage(unsigned int aMessage)
{
	if (InterlockedCompareExchange(&gInitialized, 0, 0) == 0)
		return;
	gSynth.sendMessage(aMessage);
}

// ----------------------------------------------------------------------
// KDMAPI entry points. Message layout matches KDMAPI/OmniMIDI:
// status | data1 << 8 | data2 << 16.
// ----------------------------------------------------------------------

KDMAPI_API int __stdcall InitializeKDMAPIStream()
{
	return initializeStream();
}

KDMAPI_API int __stdcall TerminateKDMAPIStream()
{
	terminateStream();
	return 1;
}

KDMAPI_API void __stdcall ResetKDMAPIStream()
{
	gSynth.reset();
}

KDMAPI_API int __stdcall ReturnKDMAPIVer(unsigned int *aMajor, unsigned int *aMinor, unsigned int *aBuild, unsigned int *aRevision)
{
	if (aMajor == 0 || aMinor == 0 || aBuild == 0 || aRevision == 0)
		return 0;

	*aMajor = 1;
	*aMinor = 0;
	*aBuild = 0;
	*aRevision = 0;
	return 1;
}

KDMAPI_API int __stdcall IsKDMAPIAvailable()
{
	return (InterlockedCompareExchange(&gInitialized, 0, 0) != 0 && gSoundFont.loaded()) ? 1 : 0;
}

KDMAPI_API int __stdcall LoadCustomSoundFontsList(const wchar_t *aSoundFontPath)
{
	if (aSoundFontPath == 0)
		return 0;

	if (WideCharToMultiByte(CP_UTF8, 0, aSoundFontPath, -1, gSoundFontPath, sizeof(gSoundFontPath), 0, 0) <= 0)
	{
		gSoundFontPath[0] = 0;
		return 0;
	}

	// Loading right away means IsKDMAPIAvailable() tells the truth before
	// the host calls InitializeKDMAPIStream.
	bool loaded = loadSoundFontList(gSoundFontPath);
	if (loaded && gSynth.getInstance())
		gSynth.setSoundFont(&gSoundFont);
	return loaded ? 1 : 0;
}

KDMAPI_API void __stdcall SendDirectData(unsigned int aMessage)
{
	sendPackedMessage(aMessage);
}

KDMAPI_API unsigned int __stdcall SendDirectDataNoBuf(unsigned int aMessage)
{
	sendPackedMessage(aMessage);
	return 0;
}

KDMAPI_API void __stdcall SendDirectLongData(void *aMidiHeader)
{
	// SysEx / long messages are not modelled.
	(void)aMidiHeader;
}

KDMAPI_API unsigned int __stdcall SendDirectLongDataNoBuf(void *aMidiHeader)
{
	(void)aMidiHeader;
	return 0;
}

KDMAPI_API int __stdcall SendCustomEvent(unsigned int aEventType, unsigned int aChannel, unsigned int aParam)
{
	int command = (int)(aEventType & 0xF0);
	int data1 = (int)(aParam & 0x7F);
	int data2 = (int)((aParam >> 8) & 0x7F);

	if (command < 0x80)
		return 0;

	unsigned int message = (unsigned int)command | (aChannel & 0x0F) |
		((unsigned int)data1 << 8) | ((unsigned int)data2 << 16);
	sendPackedMessage(message);
	return 1;
}
