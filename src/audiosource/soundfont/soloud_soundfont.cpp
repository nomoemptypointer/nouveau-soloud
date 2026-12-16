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

#include <math.h>
#include <string.h>

#include "soloud_soundfont.h"
#include "soloud_file.h"

namespace SoLoud
{
	namespace
	{
		// Generator operators we understand.
		enum
		{
			GEN_START_ADDRS_OFFSET = 0,
			GEN_END_ADDRS_OFFSET = 1,
			GEN_START_LOOP_ADDRS_OFFSET = 2,
			GEN_END_LOOP_ADDRS_OFFSET = 3,
			GEN_START_ADDRS_COARSE_OFFSET = 4,
			GEN_END_ADDRS_COARSE_OFFSET = 12,
			GEN_PAN = 17,
			GEN_DELAY_VOL_ENV = 33,
			GEN_ATTACK_VOL_ENV = 34,
			GEN_HOLD_VOL_ENV = 35,
			GEN_DECAY_VOL_ENV = 36,
			GEN_SUSTAIN_VOL_ENV = 37,
			GEN_RELEASE_VOL_ENV = 38,
			GEN_INSTRUMENT = 41,
			GEN_KEY_RANGE = 43,
			GEN_VELOCITY_RANGE = 44,
			GEN_START_LOOP_ADDRS_COARSE_OFFSET = 45,
			GEN_INITIAL_ATTENUATION = 48,
			GEN_END_LOOP_ADDRS_COARSE_OFFSET = 50,
			GEN_COARSE_TUNE = 51,
			GEN_FINE_TUNE = 52,
			GEN_SAMPLE_ID = 53,
			GEN_SAMPLE_MODES = 54,
			GEN_SCALE_TUNING = 56,
			GEN_OVERRIDING_ROOT_KEY = 58
		};

		// Record sizes, from the SF2 specification.
		enum
		{
			PRESET_HEADER_SIZE = 38,
			INSTRUMENT_SIZE = 22,
			BAG_SIZE = 4,
			GEN_SIZE = 4,
			SAMPLE_HEADER_SIZE = 46
		};

		struct Gen
		{
			unsigned short oper;
			unsigned short amount;
		};

		struct SampleRecord
		{
			unsigned int start;
			unsigned int end;
			unsigned int loopStart;
			unsigned int loopEnd;
			unsigned int sampleRate;
			int originalPitch;
			int pitchCorrection;
			int sampleType;
			int sampleLink;
		};

		// Values collected while walking an instrument's bags.
		struct InstrumentParams
		{
			void defaults()
			{
				lowKey = 0; highKey = 127;
				lowVelocity = 0; highVelocity = 127;
				hasSample = false;
				sampleId = 0;
				rootKey = -1;
				coarse = 0;
				fine = 0;
				sampleModes = 0;
				startOffset = 0;
				endOffset = 0;
				loopStartOffset = 0;
				loopEndOffset = 0;
				attCb = 0;
				pan = 0;
				sustainCb = 0;
				delayTc = -12000;
				attackTc = -12000;
				holdTc = -12000;
				decayTc = -12000;
				releaseTc = -12000;
				scaleTuning = 100;
			}

			int lowKey, highKey, lowVelocity, highVelocity;
			bool hasSample;
			int sampleId;
			int rootKey;
			int coarse, fine;
			int sampleModes;
			int startOffset, endOffset, loopStartOffset, loopEndOffset;
			int attCb, pan, sustainCb;
			int delayTc, attackTc, holdTc, decayTc, releaseTc;
			int scaleTuning;
		};

		// Values collected while walking a preset's bags. Envelope and tuning
		// values here are offsets applied on top of the instrument zone.
		struct PresetParams
		{
			void defaults()
			{
				lowKey = 0; highKey = 127;
				lowVelocity = 0; highVelocity = 127;
				hasInstrument = false;
				instrumentId = 0;
				attCb = 0;
				pan = 0;
				sustainCb = 0;
				delayTc = 0;
				attackTc = 0;
				holdTc = 0;
				decayTc = 0;
				releaseTc = 0;
				tuneCents = 0;
			}

			int lowKey, highKey, lowVelocity, highVelocity;
			bool hasInstrument;
			int instrumentId;
			int attCb, pan, sustainCb;
			int delayTc, attackTc, holdTc, decayTc, releaseTc;
			int tuneCents;
		};

		// One fully resolved instrument zone, ready to be merged into presets.
		struct InstrumentZone
		{
			int lowKey, highKey, lowVelocity, highVelocity;
			unsigned int start, end, loopStart, loopEnd;
			int loopMode;
			int stride;
			int channelOffset;
			int sampleRate;
			int rootKey;
			int attCb, pan, sustainCb;
			int delayTc, attackTc, holdTc, decayTc, releaseTc;
			int coarse, fine, tuneCents;
		};

		static unsigned int readU16(const unsigned char *aData)
		{
			return (unsigned int)aData[0] | ((unsigned int)aData[1] << 8);
		}

		static unsigned int readU32(const unsigned char *aData)
		{
			return (unsigned int)aData[0] | ((unsigned int)aData[1] << 8) |
				((unsigned int)aData[2] << 16) | ((unsigned int)aData[3] << 24);
		}

		static bool fourCC(const unsigned char *aData, const char *aId)
		{
			return memcmp(aData, aId, 4) == 0;
		}

		static int clampInt(int aValue, int aMin, int aMax)
		{
			if (aValue < aMin) return aMin;
			if (aValue > aMax) return aMax;
			return aValue;
		}

		// Record accessors. SF2 records are tightly packed and some of them are
		// 38/22/46 bytes, so they are read through explicit offsets rather than
		// struct casts (which would pick up compiler padding).
		static void readPresetHeader(const unsigned char *aData, int aIndex, unsigned short &aProgram, unsigned short &aBank, int &aBagIndex)
		{
			const unsigned char *p = aData + (size_t)aIndex * PRESET_HEADER_SIZE;
			aProgram = (unsigned short)readU16(p + 20);
			aBank = (unsigned short)readU16(p + 22);
			aBagIndex = (int)readU16(p + 24);
		}

		static int readInstrumentBagIndex(const unsigned char *aData, int aIndex)
		{
			return (int)readU16(aData + (size_t)aIndex * INSTRUMENT_SIZE + 20);
		}

		static int readBagGeneratorIndex(const unsigned char *aData, int aIndex)
		{
			return (int)readU16(aData + (size_t)aIndex * BAG_SIZE);
		}

		static Gen readGenerator(const unsigned char *aData, int aIndex)
		{
			const unsigned char *p = aData + (size_t)aIndex * GEN_SIZE;
			Gen gen;
			gen.oper = (unsigned short)readU16(p);
			gen.amount = (unsigned short)readU16(p + 2);
			return gen;
		}

		static SampleRecord readSampleHeader(const unsigned char *aData, int aIndex)
		{
			const unsigned char *p = aData + (size_t)aIndex * SAMPLE_HEADER_SIZE;
			SampleRecord s;
			s.start = readU32(p + 20);
			s.end = readU32(p + 24);
			s.loopStart = readU32(p + 28);
			s.loopEnd = readU32(p + 32);
			s.sampleRate = readU32(p + 36);
			s.originalPitch = (int)p[40];
			s.pitchCorrection = (int)(signed char)p[41];
			s.sampleType = (int)readU16(p + 44);
			s.sampleLink = (int)readU16(p + 42);
			return s;
		}

		static float timecentsToSeconds(int aTimecents)
		{
			int tc = clampInt(aTimecents, -12000, 8000);
			float seconds = (float)pow(2.0, tc / 1200.0);
			if (seconds < 0.0f) seconds = 0.0f;
			if (seconds > 60.0f) seconds = 60.0f;
			return seconds;
		}

		static float centibelsToGain(int aCentibels)
		{
			// 20 cents of attenuation per decibel.
			return (float)pow(10.0, -(double)aCentibels / 200.0);
		}

		static void applyInstrumentGenerator(InstrumentParams &aParams, const Gen &aGen)
		{
			int amount = (int)(short)aGen.amount;
			switch (aGen.oper)
			{
			case GEN_KEY_RANGE:
				aParams.lowKey = aGen.amount & 0xFF;
				aParams.highKey = (aGen.amount >> 8) & 0xFF;
				break;
			case GEN_VELOCITY_RANGE:
				aParams.lowVelocity = aGen.amount & 0xFF;
				aParams.highVelocity = (aGen.amount >> 8) & 0xFF;
				break;
			case GEN_SAMPLE_ID:
				aParams.sampleId = aGen.amount;
				aParams.hasSample = true;
				break;
			case GEN_OVERRIDING_ROOT_KEY:
				aParams.rootKey = amount;
				break;
			case GEN_SAMPLE_MODES:
				aParams.sampleModes = aGen.amount & 0x3;
				break;
			case GEN_START_ADDRS_OFFSET:
				aParams.startOffset += amount;
				break;
			case GEN_END_ADDRS_OFFSET:
				aParams.endOffset += amount;
				break;
			case GEN_START_ADDRS_COARSE_OFFSET:
				aParams.startOffset += amount * 32768;
				break;
			case GEN_END_ADDRS_COARSE_OFFSET:
				aParams.endOffset += amount * 32768;
				break;
			case GEN_START_LOOP_ADDRS_OFFSET:
				aParams.loopStartOffset += amount;
				break;
			case GEN_END_LOOP_ADDRS_OFFSET:
				aParams.loopEndOffset += amount;
				break;
			case GEN_START_LOOP_ADDRS_COARSE_OFFSET:
				aParams.loopStartOffset += amount * 32768;
				break;
			case GEN_END_LOOP_ADDRS_COARSE_OFFSET:
				aParams.loopEndOffset += amount * 32768;
				break;
			// Instrument zone generators are absolute values. A local zone
			// overrides the global zone and the defaults only apply when a
			// generator is absent, so these must be assigned, not added (adding
			// would bias timecents by the -12000 default, making envelopes
			// 1024 times too short).
			case GEN_PAN:
				aParams.pan = amount;
				break;
			case GEN_INITIAL_ATTENUATION:
				aParams.attCb = (int)aGen.amount;
				break;
			case GEN_DELAY_VOL_ENV:
				aParams.delayTc = amount;
				break;
			case GEN_ATTACK_VOL_ENV:
				aParams.attackTc = amount;
				break;
			case GEN_HOLD_VOL_ENV:
				aParams.holdTc = amount;
				break;
			case GEN_DECAY_VOL_ENV:
				aParams.decayTc = amount;
				break;
			case GEN_SUSTAIN_VOL_ENV:
				aParams.sustainCb = (int)aGen.amount;
				break;
			case GEN_RELEASE_VOL_ENV:
				aParams.releaseTc = amount;
				break;
			case GEN_COARSE_TUNE:
				aParams.coarse = amount;
				break;
			case GEN_FINE_TUNE:
				aParams.fine = amount;
				break;
			case GEN_SCALE_TUNING:
				aParams.scaleTuning = (int)aGen.amount;
				break;
			default:
				break;
			}
		}

		static void applyPresetGenerator(PresetParams &aParams, const Gen &aGen)
		{
			int amount = (int)(short)aGen.amount;
			switch (aGen.oper)
			{
			case GEN_KEY_RANGE:
				aParams.lowKey = aGen.amount & 0xFF;
				aParams.highKey = (aGen.amount >> 8) & 0xFF;
				break;
			case GEN_VELOCITY_RANGE:
				aParams.lowVelocity = aGen.amount & 0xFF;
				aParams.highVelocity = (aGen.amount >> 8) & 0xFF;
				break;
			case GEN_INSTRUMENT:
				aParams.instrumentId = aGen.amount;
				aParams.hasInstrument = true;
				break;
			case GEN_PAN:
				aParams.pan += amount;
				break;
			case GEN_INITIAL_ATTENUATION:
				aParams.attCb += (int)aGen.amount;
				break;
			case GEN_DELAY_VOL_ENV:
				aParams.delayTc += amount;
				break;
			case GEN_ATTACK_VOL_ENV:
				aParams.attackTc += amount;
				break;
			case GEN_HOLD_VOL_ENV:
				aParams.holdTc += amount;
				break;
			case GEN_DECAY_VOL_ENV:
				aParams.decayTc += amount;
				break;
			case GEN_SUSTAIN_VOL_ENV:
				aParams.sustainCb += (int)aGen.amount;
				break;
			case GEN_RELEASE_VOL_ENV:
				aParams.releaseTc += amount;
				break;
			case GEN_COARSE_TUNE:
				aParams.tuneCents += amount * 100;
				break;
			case GEN_FINE_TUNE:
				aParams.tuneCents += amount;
				break;
			default:
				break;
			}
		}
	};

	SoundFont::SoundFont()
	{
		mPresets = 0;
		mPresetCount = 0;
		mZones = 0;
		mZoneCount = 0;
		mZoneCapacity = 0;
		mSamples = 0;
		mSampleCount = 0;
	}

	SoundFont::~SoundFont()
	{
		free();
	}

	void SoundFont::free()
	{
		delete[] mPresets;
		mPresets = 0;
		mPresetCount = 0;
		delete[] mZones;
		mZones = 0;
		mZoneCount = 0;
		mZoneCapacity = 0;
		delete[] mSamples;
		mSamples = 0;
		mSampleCount = 0;
	}

	const SoundFont::Preset *SoundFont::getPreset(unsigned int aIndex) const
	{
		if (aIndex >= (unsigned int)mPresetCount)
			return 0;
		return &mPresets[aIndex];
	}

	int SoundFont::findPreset(int aBank, int aProgram) const
	{
		for (int i = 0; i < mPresetCount; i++)
		{
			if (mPresets[i].bank == aBank && mPresets[i].program == aProgram)
				return i;
		}
		return -1;
	}

	bool SoundFont::appendZone(const Zone &aZone)
	{
		if (mZoneCount >= mZoneCapacity)
		{
			int capacity = mZoneCapacity == 0 ? 256 : mZoneCapacity * 2;
			Zone *zones = new Zone[capacity];
			if (zones == 0)
				return false;
			if (mZones)
			{
				memcpy(zones, mZones, sizeof(Zone) * mZoneCount);
				delete[] mZones;
			}
			mZones = zones;
			mZoneCapacity = capacity;
		}
		mZones[mZoneCount++] = aZone;
		return true;
	}

	result SoundFont::load(const char *aFilename)
	{
		if (aFilename == 0 || aFilename[0] == 0)
			return INVALID_PARAMETER;

		free();

		DiskFile file;
		if (file.open(aFilename) != SO_NO_ERROR)
			return FILE_NOT_FOUND;

		unsigned int length = file.length();
		if (length < 12)
			return FILE_LOAD_FAILED;

		unsigned char *data = new unsigned char[length];
		if (data == 0)
			return OUT_OF_MEMORY;

		unsigned int read = file.read(data, length);
		if (read != length)
		{
			delete[] data;
			return FILE_LOAD_FAILED;
		}

		result res = parse(data, length);
		delete[] data;
		return res;
	}

	result SoundFont::loadMem(const unsigned char *aData, unsigned int aLength)
	{
		if (aData == 0 || aLength < 12)
			return INVALID_PARAMETER;

		free();

		unsigned char *copy = new unsigned char[aLength];
		if (copy == 0)
			return OUT_OF_MEMORY;
		memcpy(copy, aData, aLength);

		result res = parse(copy, aLength);
		delete[] copy;
		return res;
	}

	result SoundFont::parse(const unsigned char *aData, unsigned int aLength)
	{
		if (!fourCC(aData, "RIFF") || !fourCC(aData + 8, "sfbk"))
			return FILE_LOAD_FAILED;
		if (fourCC(aData, "RIFX"))
			return NOT_IMPLEMENTED; // big endian soundfonts are not supported

		const unsigned char *phdr = 0, *pbag = 0, *pgen = 0;
		const unsigned char *inst = 0, *ibag = 0, *igen = 0;
		const unsigned char *shdr = 0, *smpl = 0;
		unsigned int phdrSize = 0, pbagSize = 0, pgenSize = 0;
		unsigned int instSize = 0, ibagSize = 0, igenSize = 0;
		unsigned int shdrSize = 0, smplSize = 0;

		unsigned int pos = 12;
		while (pos + 8 <= aLength)
		{
			unsigned int chunkSize = readU32(aData + pos + 4);
			unsigned int dataPos = pos + 8;
			if (chunkSize > aLength || dataPos > aLength - chunkSize)
				break;

			if (fourCC(aData + pos, "LIST") && chunkSize >= 4)
			{
				const unsigned char *listType = aData + dataPos;
				unsigned int listEnd = dataPos + chunkSize;
				unsigned int sub = dataPos + 4;
				while (sub + 8 <= listEnd)
				{
					const unsigned char *subData = aData + sub + 8;
					unsigned int subSize = readU32(aData + sub + 4);
					if (subSize > listEnd - (sub + 8))
						break;

					if (fourCC(listType, "pdta"))
					{
						if (fourCC(aData + sub, "phdr")) { phdr = subData; phdrSize = subSize; }
						else if (fourCC(aData + sub, "pbag")) { pbag = subData; pbagSize = subSize; }
						else if (fourCC(aData + sub, "pgen")) { pgen = subData; pgenSize = subSize; }
						else if (fourCC(aData + sub, "inst")) { inst = subData; instSize = subSize; }
						else if (fourCC(aData + sub, "ibag")) { ibag = subData; ibagSize = subSize; }
						else if (fourCC(aData + sub, "igen")) { igen = subData; igenSize = subSize; }
						else if (fourCC(aData + sub, "shdr")) { shdr = subData; shdrSize = subSize; }
					}
					else if (fourCC(listType, "sdta"))
					{
						if (fourCC(aData + sub, "smpl")) { smpl = subData; smplSize = subSize; }
					}

					sub += 8 + subSize;
					if (subSize & 1)
						sub++;
				}
			}

			pos = dataPos + chunkSize;
			if (chunkSize & 1)
				pos++;
		}

		if (!phdr || !pbag || !pgen || !inst || !ibag || !igen || !shdr || !smpl)
			return FILE_LOAD_FAILED;

		int presetHeaderCount = (int)(phdrSize / PRESET_HEADER_SIZE);
		int instrumentCount = (int)(instSize / INSTRUMENT_SIZE);
		int sampleHeaderCount = (int)(shdrSize / SAMPLE_HEADER_SIZE);
		int presetBagCount = (int)(pbagSize / BAG_SIZE);
		int presetGenCount = (int)(pgenSize / GEN_SIZE);
		int instrumentBagCount = (int)(ibagSize / BAG_SIZE);
		int instrumentGenCount = (int)(igenSize / GEN_SIZE);

		if (presetHeaderCount < 2 || instrumentCount < 1 || sampleHeaderCount < 1)
			return FILE_LOAD_FAILED;

		// Sample data.
		mSampleCount = smplSize / 2;
		mSamples = new short[mSampleCount];
		if (mSamples == 0)
			return OUT_OF_MEMORY;
		memcpy(mSamples, smpl, (size_t)mSampleCount * 2);

		if (instrumentGenCount <= 0)
			return FILE_LOAD_FAILED;

		// ------------------------------------------------------------
		// Build the instrument zones.
		// ------------------------------------------------------------
		InstrumentZone *instrumentZones = new InstrumentZone[instrumentGenCount];
		int *instrumentFirstZone = new int[instrumentCount];
		int *instrumentZoneCount = new int[instrumentCount];
		if (instrumentZones == 0 || instrumentFirstZone == 0 || instrumentZoneCount == 0)
		{
			delete[] instrumentZones;
			delete[] instrumentFirstZone;
			delete[] instrumentZoneCount;
			return OUT_OF_MEMORY;
		}

		int instrumentZoneTotal = 0;
		for (int i = 0; i < instrumentCount - 1; i++)
		{
			InstrumentParams globalParams;
			globalParams.defaults();

			int bagStart = readInstrumentBagIndex(inst, i);
			int bagEnd = readInstrumentBagIndex(inst, i + 1);
			if (bagStart < 0) bagStart = 0;
			if (bagEnd > instrumentBagCount) bagEnd = instrumentBagCount;

			instrumentFirstZone[i] = instrumentZoneTotal;
			instrumentZoneCount[i] = 0;

			for (int bag = bagStart; bag < bagEnd; bag++)
			{
				int genStart = readBagGeneratorIndex(ibag, bag);
				int genEnd = (bag + 1 < instrumentBagCount) ? readBagGeneratorIndex(ibag, bag + 1) : instrumentGenCount;
				if (genStart < 0) genStart = 0;
				if (genStart > instrumentGenCount) genStart = instrumentGenCount;
				if (genEnd > instrumentGenCount) genEnd = instrumentGenCount;

				InstrumentParams params = globalParams;
				for (int g = genStart; g < genEnd; g++)
					applyInstrumentGenerator(params, readGenerator(igen, g));

				if (!params.hasSample)
				{
					// A bag without a sample is the instrument's global zone.
					globalParams = params;
					continue;
				}

				if (params.sampleId < 0 || params.sampleId >= sampleHeaderCount)
					continue;
				if (instrumentZoneTotal >= instrumentGenCount)
					continue;

				SampleRecord sh = readSampleHeader(shdr, params.sampleId);
				InstrumentZone &z = instrumentZones[instrumentZoneTotal];

				// Stereo pairs come in two flavors. If the linked header's data starts
				// one sample point away, the two channels are interleaved (stride 2).
				// Many fonts instead store left and right as separate mono buffers;
				// striding those by two plays them at double speed, an octave high.
				int stride = 1;
				int channelOffset = 0;
				if ((sh.sampleType == 2 || sh.sampleType == 4) &&
					sh.sampleLink >= 0 && sh.sampleLink < sampleHeaderCount)
				{
					SampleRecord linked = readSampleHeader(shdr, sh.sampleLink);
					if (linked.start + 1 == sh.start || sh.start + 1 == linked.start)
					{
						stride = 2;
						channelOffset = (sh.sampleType == 2) ? 1 : 0;
					}
				}

				long start = (long)sh.start + params.startOffset;
				long end = (long)sh.end + params.endOffset;
				long loopStart = (long)sh.loopStart + params.loopStartOffset;
				long loopEnd = (long)sh.loopEnd + params.loopEndOffset;

				if (start < 0) start = 0;
				if (end > (long)mSampleCount) end = (long)mSampleCount;
				if (end <= start)
					continue;

				z.lowKey = params.lowKey;
				z.highKey = params.highKey;
				z.lowVelocity = params.lowVelocity;
				z.highVelocity = params.highVelocity;
				z.start = (unsigned int)start;
				z.end = (unsigned int)end;
				z.loopStart = (unsigned int)(loopStart < start ? start : loopStart);
				z.loopEnd = (unsigned int)(loopEnd > end ? end : loopEnd);
				z.loopMode = params.sampleModes;
				z.stride = stride;
				z.channelOffset = channelOffset;
				z.sampleRate = sh.sampleRate > 0 ? (int)sh.sampleRate : 44100;
				z.rootKey = params.rootKey >= 0 ? params.rootKey : (sh.originalPitch == 255 ? 60 : sh.originalPitch);
				z.attCb = params.attCb;
				z.pan = params.pan;
				z.sustainCb = params.sustainCb;
				z.delayTc = params.delayTc;
				z.attackTc = params.attackTc;
				z.holdTc = params.holdTc;
				z.decayTc = params.decayTc;
				z.releaseTc = params.releaseTc;
				z.coarse = params.coarse;
				z.fine = params.fine;
				z.tuneCents = sh.pitchCorrection;
				instrumentZoneTotal++;
				instrumentZoneCount[i]++;
			}
		}

		// ------------------------------------------------------------
		// Expand presets into flat playable zones.
		// ------------------------------------------------------------
		mPresetCount = presetHeaderCount - 1;
		mPresets = new Preset[mPresetCount];
		if (mPresets == 0)
		{
			delete[] instrumentZones;
			delete[] instrumentFirstZone;
			delete[] instrumentZoneCount;
			return OUT_OF_MEMORY;
		}

		bool ok = true;
		for (int i = 0; i < mPresetCount && ok; i++)
		{
			Preset &preset = mPresets[i];
			memset(preset.name, 0, sizeof(preset.name));
			memcpy(preset.name, phdr + (size_t)i * PRESET_HEADER_SIZE, 20);
			preset.name[20] = 0;

			unsigned short program = 0, bank = 0;
			int firstBag = 0;
			readPresetHeader(phdr, i, program, bank, firstBag);
			int lastBag = 0;
			{
				unsigned short nextProgram = 0, nextBank = 0;
				readPresetHeader(phdr, i + 1, nextProgram, nextBank, lastBag);
			}
			(void)program;
			(void)bank;

			preset.program = program;
			preset.bank = bank;
			preset.firstZone = mZoneCount;

			PresetParams globalParams;
			globalParams.defaults();

			if (lastBag > presetBagCount)
				lastBag = presetBagCount;

			for (int bag = firstBag; bag < lastBag; bag++)
			{
				int genStart = readBagGeneratorIndex(pbag, bag);
				int genEnd = (bag + 1 < presetBagCount) ? readBagGeneratorIndex(pbag, bag + 1) : presetGenCount;
				if (genStart < 0) genStart = 0;
				if (genStart > presetGenCount) genStart = presetGenCount;
				if (genEnd > presetGenCount) genEnd = presetGenCount;

				PresetParams params = globalParams;
				for (int g = genStart; g < genEnd; g++)
					applyPresetGenerator(params, readGenerator(pgen, g));

				if (!params.hasInstrument)
				{
					// Global preset zone.
					globalParams = params;
					continue;
				}

				int instrumentIndex = params.instrumentId;
				if (instrumentIndex < 0 || instrumentIndex >= instrumentCount - 1)
					continue;

				int firstZone = instrumentFirstZone[instrumentIndex];
				int zoneCount = instrumentZoneCount[instrumentIndex];
				for (int iz = 0; iz < zoneCount; iz++)
				{
					const InstrumentZone &izone = instrumentZones[firstZone + iz];

					int lowKey = params.lowKey > izone.lowKey ? params.lowKey : izone.lowKey;
					int highKey = params.highKey < izone.highKey ? params.highKey : izone.highKey;
					if (lowKey > highKey)
						continue;

					int lowVelocity = params.lowVelocity > izone.lowVelocity ? params.lowVelocity : izone.lowVelocity;
					int highVelocity = params.highVelocity < izone.highVelocity ? params.highVelocity : izone.highVelocity;
					if (lowVelocity > highVelocity)
						continue;

					int stride = izone.stride;
					int frames = (int)((izone.end - izone.start) / stride);
					if (frames <= 0)
						continue;

					Zone zone;
					zone.lowKey = lowKey;
					zone.highKey = highKey;
					zone.lowVelocity = lowVelocity;
					zone.highVelocity = highVelocity;
					zone.sampleOffset = (int)izone.start + izone.channelOffset;
					zone.sampleFrames = frames;
					zone.stride = stride;
					zone.loopStart = clampInt((int)((izone.loopStart - izone.start) / stride), 0, frames);
					zone.loopEnd = clampInt((int)((izone.loopEnd - izone.start) / stride), 0, frames);
					zone.loopMode = (zone.loopEnd > zone.loopStart + 1) ? izone.loopMode : 0;
					zone.sampleRate = izone.sampleRate;
					zone.rootKey = izone.rootKey;
					zone.tuneCents = (float)(izone.tuneCents + izone.fine + izone.coarse * 100 + params.tuneCents);
					zone.gain = centibelsToGain(izone.attCb + params.attCb);
					zone.pan = (float)clampInt(izone.pan + params.pan, -500, 500) / 500.0f;
					zone.sustain = centibelsToGain(izone.sustainCb + params.sustainCb);
					if (zone.sustain > 1.0f) zone.sustain = 1.0f;
					zone.delay = timecentsToSeconds(izone.delayTc + params.delayTc);
					zone.attack = timecentsToSeconds(izone.attackTc + params.attackTc);
					zone.hold = timecentsToSeconds(izone.holdTc + params.holdTc);
					zone.decay = timecentsToSeconds(izone.decayTc + params.decayTc);
					zone.release = timecentsToSeconds(izone.releaseTc + params.releaseTc);

					if (!appendZone(zone))
					{
						ok = false;
						break;
					}
				}
			}

			preset.zoneCount = mZoneCount - preset.firstZone;
		}

		delete[] instrumentZones;
		delete[] instrumentFirstZone;
		delete[] instrumentZoneCount;

		if (!ok)
			return OUT_OF_MEMORY;

		return SO_NO_ERROR;
	}
};
