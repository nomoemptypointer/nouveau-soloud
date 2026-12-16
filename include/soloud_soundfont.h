/*
SoLoud audio engine
Copyright (c) 2013-2020 Jari Komppa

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

#ifndef SOLOUD_SOUNDFONT_H
#define SOLOUD_SOUNDFONT_H

#include "soloud.h"

namespace SoLoud
{
	// SoundFont 2 (SF2) asset.
	//
	// The file is parsed once into a flat list of playable zones: every preset
	// zone is expanded against the instrument zones it references, with key and
	// velocity ranges intersected and the generator values merged, so playback
	// never has to walk the preset/instrument hierarchy again.
	//
	// Supported: 16 bit PCM SF2 (RIFF/sfbk), key and velocity ranges, sample
	// offsets, loop modes, overriding root key, coarse/fine tuning, pitch
	// correction, initial attenuation, pan and the volume envelope
	// (delay/attack/hold/decay/sustain/release). Not supported: SF3 (Vorbis
	// samples), 24 bit samples, modulation envelopes, filter generators, and
	// true stereo playback (stereo sample pairs are played as one channel).
	class SoundFont
	{
	public:
		struct Zone
		{
			int lowKey;			// 0..127
			int highKey;
			int lowVelocity;
			int highVelocity;
			int sampleOffset;	// index into the sample data (first frame)
			int sampleFrames;	// frames available for this channel
			int loopStart;		// frame indices, relative to sampleOffset
			int loopEnd;
			int loopMode;		// 0 = none, 1 = continuous, 3 = until release
			int stride;			// 1 = mono, 2 = stereo pair (one side used)
			int sampleRate;
			int rootKey;
			float tuneCents;	// pitch correction + tuning generators
			float gain;			// linear, from initial attenuation
			float pan;			// -1..1
			float delay;		// seconds, silence before the attack
			float attack;		// seconds
			float hold;
			float decay;
			float release;
			float sustain;		// linear 0..1
		};

		struct Preset
		{
			char name[24];
			int bank;
			int program;
			int firstZone;
			int zoneCount;
		};

		SoundFont();
		~SoundFont();

		// Load from a file, through SoLoud's File abstraction.
		result load(const char *aFilename);
		// Load from memory. The data is copied.
		result loadMem(const unsigned char *aData, unsigned int aLength);

		bool loaded() const { return mPresetCount > 0; }

		unsigned int getPresetCount() const { return mPresetCount; }
		const Preset *getPreset(unsigned int aIndex) const;
		// Bank 128 is the percussion bank.
		int findPreset(int aBank, int aProgram) const;

		int getZoneCount() const { return mZoneCount; }
		const Zone *getZones() const { return mZones; }

		const short *getSampleData() const { return mSamples; }
		unsigned int getSampleCount() const { return mSampleCount; }

	private:
		result parse(const unsigned char *aData, unsigned int aLength);
		bool appendZone(const Zone &aZone);
		void free();

		Preset *mPresets;
		int mPresetCount;
		Zone *mZones;
		int mZoneCount;
		int mZoneCapacity;
		short *mSamples;
		unsigned int mSampleCount;
	};
};

#endif
