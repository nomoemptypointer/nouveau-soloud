/*
SoLoud audio engine - KDMAPI synth demo test harness

Loads the SoLoud KDMAPI synth DLL through its exports (no import library),
initializes it, plays a short scripted sequence and shuts it down again.
Use it to check that the DLL builds, exports the right entry points and
makes sound before pointing a real KDMAPI host at it.

Usage: SoLoud_KdmapiTest [path\to\dll] [path\to\soundfont.sf2]
       (defaults: SoLoud_Kdmapi.dll next to the executable, and whatever
       soundfont the DLL finds through SOLOUD_SF2 / gm.sf2 side by side)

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
#include <stdio.h>

typedef int(__stdcall *fnInitialize)();
typedef int(__stdcall *fnTerminate)();
typedef void(__stdcall *fnReset)();
typedef int(__stdcall *fnVersion)(unsigned int *, unsigned int *, unsigned int *, unsigned int *);
typedef int(__stdcall *fnAvailable)();
typedef void(__stdcall *fnSend)(unsigned int);
typedef unsigned int(__stdcall *fnSendNoBuf)(unsigned int);
typedef int(__stdcall *fnCustomEvent)(unsigned int, unsigned int, unsigned int);
typedef int(__stdcall *fnLoadSoundFonts)(const wchar_t *);

static fnSend gSend = 0;

static void sleepMs(int aMilliseconds)
{
	Sleep((DWORD)aMilliseconds);
}

static void send(int aStatus, int aData1, int aData2)
{
	if (gSend)
		gSend((unsigned int)aStatus | ((unsigned int)aData1 << 8) | ((unsigned int)aData2 << 16));
}

static void noteOn(int aChannel, int aNote, int aVelocity)
{
	printf("  note on  ch%d  note %3d  vel %3d\n", aChannel + 1, aNote, aVelocity);
	send(0x90 | aChannel, aNote, aVelocity);
}

static void noteOff(int aChannel, int aNote)
{
	printf("  note off ch%d  note %3d\n", aChannel + 1, aNote);
	send(0x80 | aChannel, aNote, 0);
}

static void programChange(int aChannel, int aProgram)
{
	printf("  program  ch%d -> %d\n", aChannel + 1, aProgram);
	send(0xC0 | aChannel, aProgram, 0);
}

static void controlChange(int aChannel, int aController, int aValue)
{
	printf("  cc %3d   ch%d -> %d\n", aController, aChannel + 1, aValue);
	send(0xB0 | aChannel, aController, aValue);
}

static int playSequence()
{
	printf("\nProgram change + chord (piano-ish)\n");
	programChange(0, 0);
	noteOn(0, 60, 100);
	noteOn(0, 64, 100);
	noteOn(0, 67, 100);
	sleepMs(900);
	noteOff(0, 60);
	noteOff(0, 64);
	noteOff(0, 67);
	sleepMs(300);

	printf("\nOrgan program + arpeggio\n");
	programChange(0, 16);
	int scale[] = { 60, 62, 64, 65, 67, 69, 71, 72 };
	for (int repeat = 0; repeat < 2; repeat++)
	{
		for (int i = 0; i < 8; i++)
		{
			noteOn(0, scale[i], 96);
			sleepMs(110);
			noteOff(0, scale[i]);
			sleepMs(20);
		}
	}

	printf("\nPitch bend on a held note\n");
	noteOn(0, 57, 110);
	for (int bend = 0; bend <= 8192; bend += 512)
	{
		send(0xE0, bend & 0x7F, (bend >> 7) & 0x7F);
		sleepMs(30);
	}
	for (int bend = 8192; bend >= 0; bend -= 512)
	{
		send(0xE0, bend & 0x7F, (bend >> 7) & 0x7F);
		sleepMs(30);
	}
	noteOff(0, 57);
	sleepMs(250);

	printf("\nSustain pedal\n");
	controlChange(0, 64, 127);
	noteOn(0, 55, 110);
	sleepMs(120);
	noteOff(0, 55);
	noteOn(0, 62, 110);
	sleepMs(500);
	controlChange(0, 64, 0);
	sleepMs(400);

	printf("\nPercussion (channel 10)\n");
	noteOn(9, 36, 120);
	sleepMs(180);
	noteOn(9, 38, 120);
	sleepMs(180);
	noteOn(9, 42, 110);
	sleepMs(120);
	noteOn(9, 42, 110);
	sleepMs(120);
	noteOn(9, 38, 100);
	noteOn(9, 36, 110);
	sleepMs(400);

	printf("\nAll notes off\n");
	controlChange(0, 123, 0);
	controlChange(9, 123, 0);
	sleepMs(400);
	return 0;
}

int main(int argc, char *argv[])
{
	const char *dllPath = argc > 1 ? argv[1] : "SoLoud_Kdmapi.dll";
	const char *sf2Path = argc > 2 ? argv[2] : 0;

	HMODULE dll = LoadLibraryA(dllPath);
	if (!dll)
	{
		printf("Failed to load '%s' (error %lu).\n", dllPath, GetLastError());
		printf("Build the SoLoud_Kdmapi target and run this from the same directory,\n");
		printf("or pass the DLL path as the first argument.\n");
		return 1;
	}

	fnInitialize initializeStream = (fnInitialize)GetProcAddress(dll, "InitializeKDMAPIStream");
	fnTerminate terminateStream = (fnTerminate)GetProcAddress(dll, "TerminateKDMAPIStream");
	fnReset resetStream = (fnReset)GetProcAddress(dll, "ResetKDMAPIStream");
	fnVersion getVersion = (fnVersion)GetProcAddress(dll, "ReturnKDMAPIVer");
	fnAvailable isAvailable = (fnAvailable)GetProcAddress(dll, "IsKDMAPIAvailable");
	gSend = (fnSend)GetProcAddress(dll, "SendDirectData");
	fnSendNoBuf sendNoBuf = (fnSendNoBuf)GetProcAddress(dll, "SendDirectDataNoBuf");
	fnCustomEvent customEvent = (fnCustomEvent)GetProcAddress(dll, "SendCustomEvent");
	fnLoadSoundFonts loadSoundFonts = (fnLoadSoundFonts)GetProcAddress(dll, "LoadCustomSoundFontsList");

	printf("Loaded %s\n", dllPath);

	if (!initializeStream || !terminateStream || !resetStream || !getVersion ||
		!isAvailable || !gSend || !sendNoBuf || !customEvent || !loadSoundFonts)
	{
		printf("Missing one or more KDMAPI exports.\n");
		FreeLibrary(dll);
		return 1;
	}

	unsigned int major = 0, minor = 0, build = 0, revision = 0;
	if (!getVersion(&major, &minor, &build, &revision))
	{
		printf("ReturnKDMAPIVer failed.\n");
		FreeLibrary(dll);
		return 1;
	}
	printf("KDMAPI version %u.%u.%u.%u\n", major, minor, build, revision);

	if (sf2Path)
	{
		wchar_t wide[MAX_PATH] = { 0 };
		MultiByteToWideChar(CP_UTF8, 0, sf2Path, -1, wide, MAX_PATH);
		printf("LoadCustomSoundFontsList(\"%s\") -> %d\n", sf2Path, loadSoundFonts(wide));
	}
	else
	{
		printf("No soundfont argument; the DLL will try SOLOUD_SF2 and gm.sf2 next to itself.\n");
	}

	if (!initializeStream())
	{
		printf("InitializeKDMAPIStream failed (no soundfont found, or no audio backend?).\n");
		FreeLibrary(dll);
		return 1;
	}
	printf("InitializeKDMAPIStream ok, IsKDMAPIAvailable = %d\n", isAvailable());

	playSequence();

	if (!terminateStream())
		printf("TerminateKDMAPIStream reported failure.\n");
	printf("TerminateKDMAPIStream ok\n");

	gSend = 0;
	FreeLibrary(dll);
	printf("\nDone. If you heard the notes, the DLL is ready to be used from a KDMAPI app.\n");
	return 0;
}
