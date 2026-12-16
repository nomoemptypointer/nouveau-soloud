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
#include <vector>

#include "soloud_midi.h"

namespace SoLoud
{
	static int toQ15(float aValue)
	{
		float scaled = aValue * 32768.0f;
		return (int)(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
	}

	void MidiSynthInstance::mixVoicesInt32Locked(float *aBuffer, unsigned int aSamplesToRead, unsigned int aBufferSize, const short *aSamples)
	{
		const unsigned int channels = mChannels > 0 ? mChannels : 2;
		const unsigned int stride = aBufferSize > 0 ? aBufferSize : aSamplesToRead;
		const bool mono = channels < 2;
		float *outL = aBuffer;
		float *outR = mono ? aBuffer : aBuffer + stride;

		// Accumulate into int32 with 15 fractional bits; saturates at int32 (no clamp at 1.0).
		std::vector<int> accLeft(aSamplesToRead, 0);
		std::vector<int> accRight(aSamplesToRead, 0);

		for (unsigned int s = 0; s < aSamplesToRead; s++)
		{
			long long left = 0;
			long long right = 0;

			for (size_t ai = 0; ai < mActive.size(); )
			{
				int index = mActive[ai];
				Voice &v = mVoices[index];

				int sampleA = 0;
				int sampleB = 0;
				unsigned int fracQ16 = 0;
				if (!advanceVoiceLocked(index, aSamples, sampleA, sampleB, fracQ16))
					continue;

				long long sampleQ15 = (long long)sampleA +
					((((long long)(sampleB - sampleA)) * (long long)fracQ16) >> 16);

				long long envQ15 = toQ15(v.env);
				long long scaled = (sampleQ15 * envQ15) >> 15;
				left += (scaled * (long long)toQ15(v.leftGain)) >> 15;
				right += (scaled * (long long)toQ15(v.rightGain)) >> 15;
				ai++;
			}

			long long _l = left;
			if (_l > 2147483647LL) _l = 2147483647LL;
			else if (_l < -2147483648LL) _l = -2147483648LL;
			long long _r = right;
			if (_r > 2147483647LL) _r = 2147483647LL;
			else if (_r < -2147483648LL) _r = -2147483648LL;
			accLeft[s] = (int)_l;
			accRight[s] = (int)_r;
		}

		for (unsigned int s = 0; s < aSamplesToRead; s++)
		{
			if (mono)
			{
				outL[s] = (float)((((long long)accLeft[s] + (long long)accRight[s]) >> 1) * (1.0 / 32768.0));
			}
			else
			{
				outL[s] = (float)(accLeft[s] * (1.0 / 32768.0));
				outR[s] = (float)(accRight[s] * (1.0 / 32768.0));
			}
		}
	}
};
