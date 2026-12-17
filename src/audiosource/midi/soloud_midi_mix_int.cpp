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
	void MidiSynthInstance::mixVoicesIntLocked(float *aBuffer, unsigned int aSamplesToRead, unsigned int aBufferSize, const short *aSamples)
	{
		const unsigned int channels = mChannels > 0 ? mChannels : 2;
		const unsigned int stride = aBufferSize > 0 ? aBufferSize : aSamplesToRead;
		const bool mono = channels < 2;
		float *outL = aBuffer;
		float *outR = mono ? aBuffer : aBuffer + stride;

		// Voice-major rendering: each voice fills the whole block before the
		// next voice starts. Accumulates in int64 Q15 with no clamp at 1.0.
		std::vector<long long> accLeft(aSamplesToRead, 0);
		std::vector<long long> accRight(aSamplesToRead, 0);

		for (size_t ai = 0; ai < mActive.size(); )
		{
			int index = mActive[ai];
			Voice &v = mVoices[index];
			if (v.zone == 0)
			{
				deactivateVoiceLocked(index);
				continue;
			}

			const SoundFont::Zone &z = *v.zone;
			bool alive = true;
			bool looping = z.loopMode == 1 || (z.loopMode == 3 && v.stage != STAGE_RELEASE);

			// Fast path: sustain, no loop, exact 1.0 step, integer position.
			if (v.stage == STAGE_SUSTAIN && !looping && v.step == 1.0 &&
				v.pos >= 0.0 && v.pos == (double)(int)v.pos)
			{
				int startFrame = (int)v.pos;
				int frames = (int)aSamplesToRead;
				if (startFrame + frames > z.sampleFrames)
					frames = z.sampleFrames - startFrame;
				if (frames <= 0)
				{
					deactivateVoiceLocked(index);
					alive = false;
				}
				else
				{
					int envQ15 = midiToQ15(v.sustainLevel);
					int leftGain = v.leftGainQ15;
					int rightGain = v.rightGainQ15;
					const short *base = aSamples + z.sampleOffset + (size_t)startFrame * z.stride;
					if (z.stride == 1)
					{
						for (int s = 0; s < frames; s++)
						{
							long long sample = base[s];
							long long scaled = (sample * envQ15) >> 15;
							accLeft[s] += (scaled * leftGain) >> 15;
							accRight[s] += (scaled * rightGain) >> 15;
						}
					}
					else
					{
						for (int s = 0; s < frames; s++)
						{
							long long sample = base[(size_t)s * z.stride];
							long long scaled = (sample * envQ15) >> 15;
							accLeft[s] += (scaled * leftGain) >> 15;
							accRight[s] += (scaled * rightGain) >> 15;
						}
					}
					v.pos += frames;
					if (frames < (int)aSamplesToRead)
					{
						deactivateVoiceLocked(index);
						alive = false;
					}
				}
			}
			else
			{
				int leftGainQ15 = v.leftGainQ15;
				int rightGainQ15 = v.rightGainQ15;
				for (unsigned int s = 0; s < aSamplesToRead; s++)
				{
					int sampleA = 0;
					int sampleB = 0;
					unsigned int fracQ16 = 0;
					if (!advanceVoiceLocked(index, aSamples, sampleA, sampleB, fracQ16))
					{
						alive = false;
						break;
					}

					long long sampleQ15 = (long long)sampleA +
						((((long long)(sampleB - sampleA)) * (long long)fracQ16) >> 16);
					long long envQ15 = midiToQ15(v.env);
					long long scaled = (sampleQ15 * envQ15) >> 15;
					accLeft[s] += (scaled * (long long)leftGainQ15) >> 15;
					accRight[s] += (scaled * (long long)rightGainQ15) >> 15;
				}
			}

			if (alive)
				ai++;
		}

		for (unsigned int s = 0; s < aSamplesToRead; s++)
		{
			if (mono)
			{
				outL[s] = (float)(((accLeft[s] + accRight[s]) >> 1) * (1.0 / 32768.0));
			}
			else
			{
				outL[s] = (float)(accLeft[s] * (1.0 / 32768.0));
				outR[s] = (float)(accRight[s] * (1.0 / 32768.0));
			}
		}
	}
};
