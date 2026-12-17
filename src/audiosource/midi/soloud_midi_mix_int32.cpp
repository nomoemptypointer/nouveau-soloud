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
#if defined(SOLOUD_SSE_INTRINSICS)
#include <emmintrin.h>
#endif

#include "soloud_midi.h"

namespace SoLoud
{
	static inline int saturatingAddInt32(int aCurrent, int aValue)
	{
		long long result = (long long)aCurrent + (long long)aValue;
		if (result > 2147483647LL)
			return 2147483647;
		if (result < -2147483648LL)
			return (-2147483647 - 1);
		return (int)result;
	}

#if defined(SOLOUD_SSE_INTRINSICS)
	static inline __m128i saturatingAddVec(__m128i a, __m128i b)
	{
		__m128i sum = _mm_add_epi32(a, b);
		__m128i sign_a = _mm_srai_epi32(a, 31);
		__m128i sign_b = _mm_srai_epi32(b, 31);
		__m128i sign_sum = _mm_srai_epi32(sum, 31);
		__m128i same_sign = _mm_cmpeq_epi32(sign_a, sign_b);
		__m128i diff_sign = _mm_xor_si128(_mm_cmpeq_epi32(sign_a, sign_sum), _mm_set1_epi32(-1));
		__m128i overflow = _mm_and_si128(same_sign, diff_sign);
		__m128i sat = _mm_or_si128(
			_mm_and_si128(sign_a, _mm_set1_epi32((int)0x80000000u)),
			_mm_andnot_si128(sign_a, _mm_set1_epi32(0x7fffffff)));
		return _mm_or_si128(_mm_and_si128(overflow, sat), _mm_andnot_si128(overflow, sum));
	}
#endif

	void MidiSynthInstance::mixVoicesInt32Locked(float *aBuffer, unsigned int aSamplesToRead, unsigned int aBufferSize, const short *aSamples)
	{
		const unsigned int channels = mChannels > 0 ? mChannels : 2;
		const unsigned int stride = aBufferSize > 0 ? aBufferSize : aSamplesToRead;
		const bool mono = channels < 2;
		float *outL = aBuffer;
		float *outR = mono ? aBuffer : aBuffer + stride;

		// Voice-major rendering: each voice fills the whole block before the
		// next voice starts. This keeps voice state in registers and gives the
		// compiler a simple inner loop to vectorize.
		std::vector<int> accLeft(aSamplesToRead, 0);
		std::vector<int> accRight(aSamplesToRead, 0);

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
			// The sample is already at the output rate, so no interpolation is
			// needed and the whole block can use one constant Q15 gain.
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
						int s = 0;
#if defined(SOLOUD_SSE_INTRINSICS)
						const __m128i zero = _mm_setzero_si128();
						const __m128i envVec = _mm_set1_epi32(envQ15);
						const __m128i gainL = _mm_set1_epi32(leftGain);
						const __m128i gainR = _mm_set1_epi32(rightGain);
						for (; s + 4 <= frames; s += 4)
						{
							__m128i packed = _mm_loadl_epi64((const __m128i *)(base + s));
							__m128i samples = _mm_unpacklo_epi16(packed, zero);
							__m128i scaled = _mm_srai_epi32(_mm_madd_epi16(samples, envVec), 15);
							__m128i left = _mm_srai_epi32(_mm_madd_epi16(scaled, gainL), 15);
							__m128i right = _mm_srai_epi32(_mm_madd_epi16(scaled, gainR), 15);
							__m128i curL = _mm_loadu_si128((const __m128i *)(accLeft.data() + s));
							__m128i curR = _mm_loadu_si128((const __m128i *)(accRight.data() + s));
							_mm_storeu_si128((__m128i *)(accLeft.data() + s), saturatingAddVec(curL, left));
							_mm_storeu_si128((__m128i *)(accRight.data() + s), saturatingAddVec(curR, right));
						}
#endif
						for (; s < frames; s++)
						{
							int sample = base[s];
							int scaled = (sample * envQ15) >> 15;
							accLeft[s] = saturatingAddInt32(accLeft[s], (scaled * leftGain) >> 15);
							accRight[s] = saturatingAddInt32(accRight[s], (scaled * rightGain) >> 15);
						}
					}
					else
					{
						for (int s = 0; s < frames; s++)
						{
							int sample = base[(size_t)s * z.stride];
							accLeft[s] = saturatingAddInt32(accLeft[s], (sample * leftGain) >> 15);
							accRight[s] = saturatingAddInt32(accRight[s], (sample * rightGain) >> 15);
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
					int left = (int)((scaled * (long long)leftGainQ15) >> 15);
					int right = (int)((scaled * (long long)rightGainQ15) >> 15);
					accLeft[s] = saturatingAddInt32(accLeft[s], left);
					accRight[s] = saturatingAddInt32(accRight[s], right);
				}
			}

			if (alive)
				ai++;
			// If the voice was deactivated, mActive changed in place, so do not
			// advance ai; the next voice is already at this slot.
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
