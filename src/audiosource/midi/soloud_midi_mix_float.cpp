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

#include <string.h>

#include "soloud_midi.h"

namespace SoLoud
{
	void MidiSynthInstance::mixVoicesFloatLocked(float *aBuffer, unsigned int aSamplesToRead, unsigned int aBufferSize, const short *aSamples)
	{
		const unsigned int channels = mChannels > 0 ? mChannels : 2;
		const unsigned int stride = aBufferSize > 0 ? aBufferSize : aSamplesToRead;
		const bool mono = channels < 2;
		float *outL = aBuffer;
		float *outR = mono ? aBuffer : aBuffer + stride;

		for (unsigned int s = 0; s < aSamplesToRead; s++)
		{
			float left = 0.0f;
			float right = 0.0f;

			for (size_t ai = 0; ai < mActive.size(); )
			{
				int index = mActive[ai];
				Voice &v = mVoices[index];

				int sampleA = 0;
				int sampleB = 0;
				unsigned int fracQ16 = 0;
				if (!advanceVoiceLocked(index, aSamples, sampleA, sampleB, fracQ16))
					continue;

				float a = (float)sampleA * (1.0f / 32768.0f);
				float b = (float)sampleB * (1.0f / 32768.0f);
				float frac = (float)fracQ16 * (1.0f / 65536.0f);
				float value = a + (b - a) * frac;

				float sample = value * v.env;
				left += sample * v.leftGain;
				right += sample * v.rightGain;
				ai++;
			}

			if (mono)
			{
				outL[s] = (left + right) * 0.5f;
			}
			else
			{
				outL[s] = left;
				outR[s] = right;
			}
		}
	}
};
