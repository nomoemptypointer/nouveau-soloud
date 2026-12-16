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
   in a product, an acknowledgment in the product documentation will be
   appreciated but is not required.

   2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.

   3. This notice may not be removed or altered from any source
   distribution.
*/

#include <math.h>
#include <string.h>

#include "soloud_midi.h"

namespace SoLoud
{
	bool MidiSynthInstance::advanceVoiceLocked(int aIndex, const short *aSamples, int &aSampleA, int &aSampleB, unsigned int &aFracQ16)
	{
		Voice &v = mVoices[aIndex];
		if (v.zone == 0)
		{
			deactivateVoiceLocked(aIndex);
			return false;
		}

		switch (v.stage)
		{
		case STAGE_DELAY:
			v.delayRemaining -= 1.0;
			if (v.delayRemaining <= 0.0)
			{
				v.stage = STAGE_ATTACK;
				v.env = 0.0f;
			}
			break;
		case STAGE_ATTACK:
			v.env += v.attackInc;
			if (v.env >= 1.0f)
			{
				v.env = 1.0f;
				if (v.holdRemaining > 0.0)
					v.stage = STAGE_HOLD;
				else if (v.decayMul > 0.0f && v.sustainLevel < 1.0f)
					v.stage = STAGE_DECAY;
				else
				{
					v.stage = STAGE_SUSTAIN;
					v.env = v.sustainLevel;
				}
			}
			break;
		case STAGE_HOLD:
			v.holdRemaining -= 1.0;
			if (v.holdRemaining <= 0.0)
			{
				if (v.decayMul > 0.0f && v.sustainLevel < 1.0f)
					v.stage = STAGE_DECAY;
				else
				{
					v.stage = STAGE_SUSTAIN;
					v.env = v.sustainLevel;
				}
			}
			break;
		case STAGE_DECAY:
			v.env *= v.decayMul;
			if (v.env <= v.sustainLevel || v.env <= 1.0e-6f)
			{
				v.env = v.sustainLevel;
				v.stage = STAGE_SUSTAIN;
			}
			break;
		case STAGE_SUSTAIN:
			v.env = v.sustainLevel;
			break;
		case STAGE_RELEASE:
			v.env *= v.releaseMul;
			if (v.env <= 1.0e-5f)
			{
				v.env = 0.0f;
				deactivateVoiceLocked(aIndex);
				return false;
			}
			break;
		default:
			deactivateVoiceLocked(aIndex);
			return false;
		}

		const SoundFont::Zone &z = *v.zone;
		bool looping = z.loopMode == 1 || (z.loopMode == 3 && v.stage != STAGE_RELEASE);
		if (looping)
		{
			double loopLength = (double)(z.loopEnd - z.loopStart);
			if (loopLength > 0.0)
			{
				while (v.pos >= z.loopEnd)
					v.pos -= loopLength;
			}
		}

		if (v.pos >= (double)z.sampleFrames || v.pos < 0.0)
		{
			deactivateVoiceLocked(aIndex);
			return false;
		}

		int sampleIndex = (int)v.pos;
		unsigned int fracQ16 = (unsigned int)((v.pos - (double)sampleIndex) * 65536.0 + 0.5);
		if (fracQ16 > 65535)
			fracQ16 = 65535;
		const short *base = aSamples + z.sampleOffset;
		aSampleA = base[(size_t)sampleIndex * z.stride];
		aSampleB = (sampleIndex + 1 < z.sampleFrames) ?
			base[(size_t)(sampleIndex + 1) * z.stride] : aSampleA;
		aFracQ16 = fracQ16;

		v.pos += v.step;
		return true;
	}
};
