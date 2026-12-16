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
#include "soloud.h"
#include "soloud_internal.h"

namespace SoLoud
{

#define FIXPOINT_FRAC_BITS 20
#define FIXPOINT_FRAC_MUL (1 << FIXPOINT_FRAC_BITS)
#define FIXPOINT_FRAC_MASK ((1 << FIXPOINT_FRAC_BITS) - 1)

	static float catmullrom(float t, float p0, float p1, float p2, float p3)
	{
		return 0.5f * (
			(2 * p1) +
			(-p0 + p2) * t +
			(2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t +
			(-p0 + 3 * p1 - 3 * p2 + p3) * t * t * t
			);
	}

	void resample_catmullrom(float* aSrc,
		float* aSrc1,
		float* aDst,
		int aSrcOffset,
		int aDstSampleCount,
		int aStepFixed)
	{
		int i;
		int pos = aSrcOffset;

		// Fast path: exact 1.0 step. Catmull-Rom at t=0 also returns the
		// previous sample, so reuse the linear fast path.
		if (aStepFixed == FIXPOINT_FRAC_MUL)
		{
			int p0 = aSrcOffset >> FIXPOINT_FRAC_BITS;
			if (aDstSampleCount > 0 && p0 >= 0 && p0 + aDstSampleCount - 1 < SAMPLE_GRANULARITY)
			{
				if (p0 == 0)
				{
					aDst[0] = aSrc1[SAMPLE_GRANULARITY - 1];
					if (aDstSampleCount > 1)
						memcpy(aDst + 1, aSrc, (aDstSampleCount - 1) * sizeof(float));
				}
				else
				{
					memcpy(aDst, aSrc + p0 - 1, aDstSampleCount * sizeof(float));
				}
				return;
			}
		}

		for (i = 0; i < aDstSampleCount; i++, pos += aStepFixed)
		{
			int p = pos >> FIXPOINT_FRAC_BITS;
			int f = pos & FIXPOINT_FRAC_MASK;

			float s0, s1, s2, s3;

			if (p < 3)
			{
				s3 = aSrc1[512 + p - 3];
			}
			else
			{
				s3 = aSrc[p - 3];
			}

			if (p < 2)
			{
				s2 = aSrc1[512 + p - 2];
			}
			else
			{
				s2 = aSrc[p - 2];
			}

			if (p < 1)
			{
				s1 = aSrc1[512 + p - 1];
			}
			else
			{
				s1 = aSrc[p - 1];
			}

			s0 = aSrc[p];

			aDst[i] = catmullrom(f / (float)FIXPOINT_FRAC_MUL, s3, s2, s1, s0);
		}
	}

	void resample_linear(float* aSrc,
		float* aSrc1,
		float* aDst,
		int aSrcOffset,
		int aDstSampleCount,
		int aStepFixed)
	{
				int i;
		int pos = aSrcOffset;

		// Fast path: no resampling is needed when the step is exactly 1.0.
		// Linear interpolation then reduces to a one-sample-delayed copy, so
		// handle it directly instead of looping.
		if (aStepFixed == FIXPOINT_FRAC_MUL)
		{
			int p0 = aSrcOffset >> FIXPOINT_FRAC_BITS;
			if (aDstSampleCount > 0 && p0 >= 0 && p0 + aDstSampleCount - 1 < SAMPLE_GRANULARITY)
			{
				if (p0 == 0)
				{
					aDst[0] = aSrc1[SAMPLE_GRANULARITY - 1];
					if (aDstSampleCount > 1)
						memcpy(aDst + 1, aSrc, (aDstSampleCount - 1) * sizeof(float));
				}
				else
				{
					memcpy(aDst, aSrc + p0 - 1, aDstSampleCount * sizeof(float));
				}
				return;
			}
		}

		for (i = 0; i < aDstSampleCount; i++, pos += aStepFixed)
		{
			int p = pos >> FIXPOINT_FRAC_BITS;
			int f = pos & FIXPOINT_FRAC_MASK;

#ifdef _DEBUG
			if (p >= SAMPLE_GRANULARITY || p < 0)
			{
				// This should never actually happen
				p = SAMPLE_GRANULARITY - 1;
			}
#endif
			float s1 = aSrc1[SAMPLE_GRANULARITY - 1];
			float s2 = aSrc[p];
			if (p != 0)
			{
				s1 = aSrc[p - 1];
			}
			aDst[i] = s1 + (s2 - s1) * f * (1 / (float)FIXPOINT_FRAC_MUL);
		}
	}

	void resample_point(float* aSrc,
		float* aSrc1,
		float* aDst,
		int aSrcOffset,
		int aDstSampleCount,
		int aStepFixed)
	{
		int i;
		int pos = aSrcOffset;

		// Fast path: exact 1.0 step is a direct copy.
		if (aStepFixed == FIXPOINT_FRAC_MUL)
		{
			int p0 = aSrcOffset >> FIXPOINT_FRAC_BITS;
			if (aDstSampleCount > 0 && p0 >= 0 && p0 + aDstSampleCount <= SAMPLE_GRANULARITY)
			{
				memcpy(aDst, aSrc + p0, aDstSampleCount * sizeof(float));
				return;
			}
		}

		for (i = 0; i < aDstSampleCount; i++, pos += aStepFixed)
		{
			int p = pos >> FIXPOINT_FRAC_BITS;
			aDst[i] = aSrc[p];
		}
	}

}
