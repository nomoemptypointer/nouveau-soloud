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
	// Natural log of 100 dB (10^5). SoundFont decay and release times are the
	// time for a 100 dB level change, and both stages follow an exponential
	// curve, so the per-sample factor is exp(-ENV_DECAY_NEPERS / (time * rate)).
	static const double ENV_DECAY_NEPERS = 11.512925465;

	// A stolen voice fades out over this many seconds instead of cutting hard,
	static const double STEAL_FADE_SECONDS = 0.005;

	static float midiClamp(float aValue, float aMin, float aMax)
	{
		if (aValue < aMin) return aMin;
		if (aValue > aMax) return aMax;
		return aValue;
	}

	static float velocityToGain(int aVelocity)
	{
		float v = (float)aVelocity / 127.0f;
		return (float)pow(v, 1.4);
	}

	MidiSynthInstance::MidiSynthInstance(MidiSynth *aParent)
	{
		mParent = aParent;
		memset(mChannelState, 0, sizeof(mChannelState));
		for (int i = 0; i < CHANNEL_COUNT; i++)
		{
			mChannelState[i].bank = 0;
			mChannelState[i].program = 0;
			mChannelState[i].volume = 127;
			mChannelState[i].expression = 127;
			mChannelState[i].pan = 64;
			mChannelState[i].bend = 0;
			mChannelState[i].sustain = 0;
		}
		mActiveVoices = 0;
		mVoicePolicy = VOICE_POLICY_SKIP;
		mVoiceLimit = DEFAULT_VOICE_LIMIT;
		mStealScanLimit = 6;
		mNextStealSearchIndex = 0;
		mVoiceOrder = 0;
		mAttackOverride = -1.0f;
		mDecayOverride = -1.0f;
		mSustainOverride = -1.0f;
		mReleaseOverride = -1.0f;
	}

	void MidiSynthInstance::deactivateVoiceLocked(int aIndex)
	{
		Voice &v = mVoices[aIndex];
		if ((v.flags & VOICE_ACTIVE) == 0)
			return;

		int pos = v.activePos;
		if (pos >= 0 && pos < (int)mActive.size())
		{
			int last = mActive.back();
			mActive[pos] = last;
			mVoices[last].activePos = pos;
			mActive.pop_back();
		}
		v.flags &= (unsigned char)~VOICE_ACTIVE;
		v.activePos = -1;
		mFreeSlots.push_back(aIndex);
	}

	void MidiSynthInstance::fadeVoiceOutLocked(int aIndex)
	{
		Voice &v = mVoices[aIndex];
		v.flags = (unsigned char)((v.flags & ~VOICE_HELD) | VOICE_FADING);
		v.stage = (unsigned char)STAGE_RELEASE;
		float samplerate = mSamplerate > 0 ? mSamplerate : 48000.0f;
		v.releaseMul = (float)exp(-ENV_DECAY_NEPERS / (STEAL_FADE_SECONDS * (double)samplerate));
	}

	int MidiSynthInstance::allocateVoice(unsigned long long aSkipFromOrder)
	{
		int index = -1;
		int activeCount = (int)mActive.size();
		if (activeCount >= mVoiceLimit)
		{
			// Fading (stolen) voices stay in mActive for a few milliseconds but
			// do not count against the limit.
			int sounding = 0;
			for (int i = 0; i < activeCount; i++)
			{
				if ((mVoices[mActive[i]].flags & VOICE_FADING) == 0)
					sounding++;
			}
			activeCount = sounding;
		}

		if (activeCount >= mVoiceLimit)
		{
			// At the limit: honor the voice policy. The policy chooses among
			// sounding voices across every channel.
			if (mVoicePolicy == VOICE_POLICY_SKIP)
				return -1;

			int victimSlot = -1;
			if (mVoicePolicy == VOICE_POLICY_STEAL_OLDEST)
			{
				victimSlot = findVoiceToSteal();
			}
			else
			{
				float lowest = 1.0e9f;
				bool found = false;
				for (size_t i = 0; i < mActive.size(); i++)
				{
					const Voice &v = mVoices[mActive[i]];
					if (v.flags & VOICE_FADING)
						continue;
					// Never steal a voice this note-on just started: a fresh
					// voice is the quietest thing around and would cut its own
					// layer.
					if (v.startOrder >= aSkipFromOrder)
						continue;
					float level = v.env * (v.leftGain + v.rightGain);
					if (!found || level < lowest)
					{
						lowest = level;
						victimSlot = mActive[i];
						found = true;
					}
				}
			}
			if (victimSlot < 0)
				return -1;

			// Fade the stolen voice out briefly; it keeps its slot until the
			// fade ends, so the new voice takes a free or fresh slot.
			fadeVoiceOutLocked(victimSlot);
		}

		if (!mFreeSlots.empty())
		{
			index = mFreeSlots.back();
			mFreeSlots.pop_back();
		}
		else
		{
			// Grow the pool on demand, so a high voice limit costs only the
			// memory that sounding voices actually use.
			index = (int)mVoices.size();
			Voice empty;
			memset(&empty, 0, sizeof(Voice));
			empty.activePos = -1;
			mVoices.push_back(empty);
		}

		Voice &v = mVoices[index];
		memset(&v, 0, sizeof(Voice));
		v.flags = VOICE_ACTIVE;
		v.activePos = (int)mActive.size();
		mActive.push_back(index);
		return index;
	}

	// Steal score based on umix's VoiceHandler.GetVoiceStealScore, tuned for
	//  - inactive or fading voices: never chosen
	//  - released voices: 2^32 + (envelope * volume Q15 << 16) + age
	//  - active voices:   2^48 + (velocity * volume Q15 << 16) + age
	// The lowest score is stolen, so released and quiet notes go before loud
	// held notes, even when the loud notes are old. The scan below only looks
	// at mStealScanLimit voices per steal, starting where the last scan ended.
	unsigned long long MidiSynthInstance::voiceStealScore(const Voice &aVoice) const
	{
		if ((aVoice.flags & VOICE_ACTIVE) == 0 || (aVoice.flags & VOICE_FADING))
			return ~0ULL;

		unsigned int age = (unsigned int)aVoice.startOrder;
		float volume = velocityToGain(aVoice.velocity) * (aVoice.zone ? aVoice.zone->gain : 1.0f);
		if (aVoice.channel < CHANNEL_COUNT)
		{
			const Channel &ch = mChannelState[aVoice.channel];
			volume *= (ch.volume / 127.0f) * (ch.expression / 127.0f);
		}
		int effectiveVolumeQ15 = (int)(midiClamp(volume, 0.0f, 1.0f) * 32767.0f + 0.5f);

		if (aVoice.stage == (unsigned char)STAGE_RELEASE)
		{
			int effectiveGainQ15 = (int)(midiClamp(aVoice.env, 0.0f, 1.0f) * 32767.0f + 0.5f);
			unsigned long long loudness = (unsigned long long)(((long long)effectiveGainQ15 * effectiveVolumeQ15) >> 15);
			return (1ULL << 32) + (loudness << 16) + (unsigned long long)age;
		}
		return (1ULL << 48) + ((unsigned long long)effectiveVolumeQ15 << 16) + (unsigned long long)age;
	}

	int MidiSynthInstance::findVoiceToSteal()
	{
		int activeCount = (int)mActive.size();
		if (activeCount == 0)
			return -1;

		int activeIndex = mNextStealSearchIndex;
		if (activeIndex < 0 || activeIndex >= activeCount)
			activeIndex = 0;

		int bestVoice = -1;
		unsigned long long bestScore = ~0ULL;
		int scanned = 0;
		int steps = 0;
		while (steps < activeCount && scanned < mStealScanLimit)
		{
			int voiceIndex = mActive[activeIndex];
			steps++;
			activeIndex++;
			if (activeIndex == activeCount)
				activeIndex = 0;

			const Voice &v = mVoices[voiceIndex];
			if (v.flags & VOICE_FADING)
				continue;
			unsigned long long score = voiceStealScore(v);
			if (bestVoice < 0 || score < bestScore)
			{
				bestScore = score;
				bestVoice = voiceIndex;
			}
			scanned++;
		}

		mNextStealSearchIndex = activeIndex;
		return bestVoice;
	}

	void MidiSynthInstance::updateVoiceStepLocked(Voice &aVoice)
	{
		if (aVoice.zone == 0)
			return;

		float samplerate = mSamplerate > 0 ? mSamplerate : 48000.0f;
		int bend = (aVoice.channel < CHANNEL_COUNT) ? mChannelState[aVoice.channel].bend : 0;
		float bendCents = (float)bend / 8192.0f * 200.0f;
		double cents = (double)(aVoice.note - aVoice.zone->rootKey) * 100.0
			- (double)aVoice.zone->tuneCents + (double)bendCents;
		aVoice.step = pow(2.0, cents / 1200.0) * (double)aVoice.zone->sampleRate / (double)samplerate;
	}

	void MidiSynthInstance::setSamplerate(float aSamplerate)
	{
		if (aSamplerate <= 0)
			return;

		std::lock_guard<std::mutex> lock(mLock);
		mSamplerate = aSamplerate;
		for (size_t i = 0; i < mActive.size(); i++)
		{
			Voice &v = mVoices[mActive[i]];
			if ((v.flags & VOICE_FADING) == 0)
				updateVoiceStepLocked(v);
		}
	}

	void MidiSynthInstance::setVoicePolicy(int aPolicy)
	{
		std::lock_guard<std::mutex> lock(mLock);
		mVoicePolicy = aPolicy;
	}

	int MidiSynthInstance::getVoicePolicy()
	{
		std::lock_guard<std::mutex> lock(mLock);
		return mVoicePolicy;
	}

	void MidiSynthInstance::setVoiceLimit(int aLimit)
	{
		if (aLimit < 1)
			aLimit = 1;
		std::lock_guard<std::mutex> lock(mLock);
		mVoiceLimit = aLimit;
	}

	int MidiSynthInstance::getVoiceLimit()
	{
		std::lock_guard<std::mutex> lock(mLock);
		return mVoiceLimit;
	}

	void MidiSynthInstance::setStealScanLimit(int aLimit)
	{
		if (aLimit < 1)
			aLimit = 1;
		std::lock_guard<std::mutex> lock(mLock);
		mStealScanLimit = aLimit;
	}

	int MidiSynthInstance::getStealScanLimit()
	{
		std::lock_guard<std::mutex> lock(mLock);
		return mStealScanLimit;
	}

	void MidiSynthInstance::setEnvelopeOverrides(float aAttack, float aDecay, float aSustain, float aRelease)
	{
		std::lock_guard<std::mutex> lock(mLock);
		mAttackOverride = aAttack;
		mDecayOverride = aDecay;
		mSustainOverride = aSustain;
		mReleaseOverride = aRelease;
	}

	int MidiSynthInstance::resolvePreset(unsigned char aChannel)
	{
		SoundFont *sf = mParent ? mParent->getSoundFont() : 0;
		if (sf == 0 || !sf->loaded())
			return -1;

		Channel &ch = mChannelState[aChannel];
		int bank = (aChannel == DRUM_CHANNEL) ? DRUM_BANK : ch.bank;
		int preset = sf->findPreset(bank, ch.program);
		if (preset < 0 && bank != 0)
			preset = sf->findPreset(0, ch.program);
		if (preset < 0)
			preset = sf->findPreset(bank, 0);
		if (preset < 0)
			preset = sf->findPreset(0, 0);
		return preset;
	}

	void MidiSynthInstance::updateChannelGains(unsigned char aChannel)
	{
		Channel &ch = mChannelState[aChannel];
		float gain = (ch.volume / 127.0f) * (ch.expression / 127.0f);
		float channelPan = midiClamp(((int)ch.pan - 64) / 63.0f, -1.0f, 1.0f);

		for (size_t i = 0; i < mActive.size(); i++)
		{
			Voice &v = mVoices[mActive[i]];
			if (v.channel != aChannel || (v.flags & VOICE_FADING))
				continue;

			float pan = midiClamp(channelPan + (v.zone ? v.zone->pan : 0.0f), -1.0f, 1.0f);
			float voiceGain = velocityToGain(v.velocity) * gain * (v.zone ? v.zone->gain : 1.0f);
			v.leftGain = (float)sqrt((1.0f - pan) * 0.5f) * voiceGain;
			v.rightGain = (float)sqrt((1.0f + pan) * 0.5f) * voiceGain;
		}
	}

	void MidiSynthInstance::noteOnLocked(unsigned char aChannel, unsigned char aNote, unsigned char aVelocity)
	{
		if (aVelocity == 0)
		{
			noteOffLocked(aChannel, aNote);
			return;
		}

		SoundFont *sf = mParent ? mParent->getSoundFont() : 0;
		if (sf == 0 || !sf->loaded())
			return;

		int presetIndex = resolvePreset(aChannel);
		if (presetIndex < 0)
			return;

		const SoundFont::Preset *preset = sf->getPreset((unsigned int)presetIndex);
		const SoundFont::Zone *zones = sf->getZones();
		float samplerate = mSamplerate > 0 ? mSamplerate : 48000.0f;
		Channel &ch = mChannelState[aChannel];
		float channelGain = (ch.volume / 127.0f) * (ch.expression / 127.0f);
		float channelPan = midiClamp(((int)ch.pan - 64) / 63.0f, -1.0f, 1.0f);
		float velocityGain = velocityToGain(aVelocity);
		unsigned long long noteStartOrder = mVoiceOrder;

		for (int i = 0; i < preset->zoneCount; i++)
		{
			const SoundFont::Zone &z = zones[preset->firstZone + i];
			if (aNote < z.lowKey || aNote > z.highKey)
				continue;
			if (aVelocity < z.lowVelocity || aVelocity > z.highVelocity)
				continue;

			int index = allocateVoice(noteStartOrder);
			if (index < 0)
				return; // voices are full and the policy says not to steal
			Voice &v = mVoices[index];

			// Effective ADSR for this voice: a renderer/synth override wins,
			// otherwise the SoundFont zone value is used. A new attack override
			// drops the SoundFont delay and hold so the requested attack starts
			// right away.
			float attack = mAttackOverride >= 0.0f ? mAttackOverride : z.attack;
			float hold = mAttackOverride >= 0.0f ? 0.0f : z.hold;
			float delay = mAttackOverride >= 0.0f ? 0.0f : z.delay;
			float decay = mDecayOverride >= 0.0f ? mDecayOverride : z.decay;
			float sustain = mSustainOverride >= 0.0f ? mSustainOverride : z.sustain;

			v.channel = aChannel;
			v.note = aNote;
			v.velocity = aVelocity;
			v.zone = &z;
			v.startOrder = mVoiceOrder++;
			updateVoiceStepLocked(v);
			v.pos = 0.0;
			v.env = 0.0f;
			v.sustainLevel = midiClamp(sustain, 0.0f, 1.0f);
			v.attackInc = attack > 0.0f ? 1.0f / (attack * samplerate) : 1.0f;
			v.holdRemaining = hold * samplerate;
			v.delayRemaining = delay * samplerate;
			v.decayMul = decay > 0.0f ? (float)exp(-ENV_DECAY_NEPERS / ((double)decay * (double)samplerate)) : 0.0f;
			v.releaseMul = 1.0f;

			if (delay > 0.0f)
				v.stage = (unsigned char)STAGE_DELAY;
			else if (attack > 0.0f)
				v.stage = (unsigned char)STAGE_ATTACK;
			else if (hold > 0.0f)
			{
				v.stage = (unsigned char)STAGE_HOLD;
				v.env = 1.0f;
			}
			else if (decay > 0.0f && v.sustainLevel < 1.0f)
			{
				v.stage = (unsigned char)STAGE_DECAY;
				v.env = 1.0f;
			}
			else
			{
				v.stage = (unsigned char)STAGE_SUSTAIN;
				v.env = v.sustainLevel;
			}

			float pan = midiClamp(channelPan + z.pan, -1.0f, 1.0f);
			float gain = velocityGain * channelGain * z.gain;
			v.leftGain = (float)sqrt((1.0f - pan) * 0.5f) * gain;
			v.rightGain = (float)sqrt((1.0f + pan) * 0.5f) * gain;
		}
	}

	bool MidiSynthInstance::releaseKeepsVoice(const Voice &aVoice) const
	{
		if (aVoice.env <= 0.0f)
			return false;
		float release = mReleaseOverride >= 0.0f ? mReleaseOverride : (aVoice.zone ? aVoice.zone->release : 0.0f);
		return release > 0.0f;
	}

	void MidiSynthInstance::releaseVoice(int aIndex)
	{
		Voice &v = mVoices[aIndex];
		if ((v.flags & VOICE_ACTIVE) == 0 || (v.flags & VOICE_FADING))
			return;
		v.stage = (unsigned char)STAGE_RELEASE;
		v.flags &= (unsigned char)~VOICE_HELD;
		float samplerate = mSamplerate > 0 ? mSamplerate : 48000.0f;
		float release = mReleaseOverride >= 0.0f ? mReleaseOverride : (v.zone ? v.zone->release : 0.0f);
		if (release <= 0.0f || v.env <= 0.0f)
		{
			v.env = 0.0f;
			deactivateVoiceLocked(aIndex);
			return;
		}
		// Exponential release from the current level: the level falls by about
		// 100 dB over the release time, so a note released early in its attack
		// fades smoothly instead of jumping to zero.
		v.releaseMul = (float)exp(-ENV_DECAY_NEPERS / ((double)release * (double)samplerate));
	}

	void MidiSynthInstance::noteOffLocked(unsigned char aChannel, unsigned char aNote)
	{
		bool sustained = mChannelState[aChannel].sustain != 0;
		for (size_t ai = 0; ai < mActive.size(); )
		{
			int index = mActive[ai];
			Voice &v = mVoices[index];
			if (v.channel != aChannel || v.note != aNote || (v.flags & VOICE_FADING))
			{
				ai++;
				continue;
			}
			if (sustained)
			{
				v.flags |= VOICE_HELD;
				ai++;
				continue;
			}
			bool stays = releaseKeepsVoice(v);
			releaseVoice(index);
			if (stays)
				ai++;
			// If the voice was removed, a different active voice was swapped
			// into ai and must be checked next.
		}
	}

	void MidiSynthInstance::releaseHeldNotesLocked(unsigned char aChannel)
	{
		for (size_t ai = 0; ai < mActive.size(); )
		{
			int index = mActive[ai];
			Voice &v = mVoices[index];
			if (!((v.flags & VOICE_HELD) && v.channel == aChannel) || (v.flags & VOICE_FADING))
			{
				ai++;
				continue;
			}
			bool stays = releaseKeepsVoice(v);
			releaseVoice(index);
			if (stays)
				ai++;
		}
	}

	void MidiSynthInstance::controlChangeLocked(unsigned char aChannel, unsigned char aController, unsigned char aValue)
	{
		Channel &ch = mChannelState[aChannel];
		switch (aController)
		{
		case 0: // bank select (MSB)
			ch.bank = (unsigned short)((ch.bank & 0x7F) | ((aValue & 0x7F) << 7));
			break;
		case 32: // bank select (LSB)
			ch.bank = (unsigned short)((ch.bank & (0x7F << 7)) | (aValue & 0x7F));
			break;
		case 7:
			ch.volume = aValue & 0x7F;
			updateChannelGains(aChannel);
			break;
		case 10:
			ch.pan = aValue & 0x7F;
			updateChannelGains(aChannel);
			break;
		case 11:
			ch.expression = aValue & 0x7F;
			updateChannelGains(aChannel);
			break;
		case 64:
			ch.sustain = (aValue >= 64) ? 1 : 0;
			if (!ch.sustain)
				releaseHeldNotesLocked(aChannel);
			break;
		case 120: // all sound off
			for (size_t ai = mActive.size(); ai > 0; )
			{
				ai--;
				int index = mActive[ai];
				Voice &v = mVoices[index];
				if (v.channel == aChannel)
				{
					v.env = 0.0f;
					deactivateVoiceLocked(index);
				}
			}
			break;
		case 121: // reset all controllers
			ch.volume = 127;
			ch.expression = 127;
			ch.pan = 64;
			ch.bend = 0;
			ch.sustain = 0;
			releaseHeldNotesLocked(aChannel);
			updateChannelGains(aChannel);
			break;
		case 123: // all notes off
			for (size_t ai = 0; ai < mActive.size(); )
			{
				int index = mActive[ai];
				Voice &v = mVoices[index];
				if (v.channel != aChannel || (v.flags & VOICE_FADING))
				{
					ai++;
					continue;
				}
				bool stays = releaseKeepsVoice(v);
				releaseVoice(index);
				if (stays)
					ai++;
			}
			break;
		default:
			break;
		}
	}

	void MidiSynthInstance::noteOn(int aChannel, int aNote, int aVelocity)
	{
		if (aChannel < 0 || aChannel >= CHANNEL_COUNT)
			return;
		if (aNote < 0 || aNote > 127)
			return;
		if (aVelocity < 0) aVelocity = 0;
		if (aVelocity > 127) aVelocity = 127;
		std::lock_guard<std::mutex> lock(mLock);
		noteOnLocked((unsigned char)aChannel, (unsigned char)aNote, (unsigned char)aVelocity);
	}

	void MidiSynthInstance::noteOff(int aChannel, int aNote)
	{
		if (aChannel < 0 || aChannel >= CHANNEL_COUNT)
			return;
		if (aNote < 0 || aNote > 127)
			return;
		std::lock_guard<std::mutex> lock(mLock);
		noteOffLocked((unsigned char)aChannel, (unsigned char)aNote);
	}

	void MidiSynthInstance::programChange(int aChannel, int aBank, int aProgram)
	{
		std::lock_guard<std::mutex> lock(mLock);
		if (aChannel < 0 || aChannel >= CHANNEL_COUNT)
			return;
		if (aBank < 0) aBank = 0;
		if (aBank > 16383) aBank = 16383;
		mChannelState[aChannel].bank = (unsigned short)aBank;
		mChannelState[aChannel].program = (unsigned char)(aProgram & 0x7F);
	}

	void MidiSynthInstance::controlChange(int aChannel, int aController, int aValue)
	{
		if (aChannel < 0 || aChannel >= CHANNEL_COUNT)
			return;
		if (aController < 0) aController = 0;
		if (aController > 127) aController = 127;
		if (aValue < 0) aValue = 0;
		if (aValue > 127) aValue = 127;
		std::lock_guard<std::mutex> lock(mLock);
		controlChangeLocked((unsigned char)aChannel, (unsigned char)aController, (unsigned char)aValue);
	}

	void MidiSynthInstance::pitchBend(int aChannel, int aValue)
	{
		if (aChannel < 0 || aChannel >= CHANNEL_COUNT)
			return;
		if (aValue < -8192) aValue = -8192;
		if (aValue > 8191) aValue = 8191;
		std::lock_guard<std::mutex> lock(mLock);
		mChannelState[aChannel].bend = (short)aValue;

		// Retune the voices that are already sounding.
		for (size_t i = 0; i < mActive.size(); i++)
		{
			Voice &v = mVoices[mActive[i]];
			if (v.channel == aChannel && (v.flags & VOICE_FADING) == 0)
				updateVoiceStepLocked(v);
		}
	}

	void MidiSynthInstance::allNotesOff(bool aHard)
	{
		std::lock_guard<std::mutex> lock(mLock);
		if (aHard)
		{
			killAllLocked();
			return;
		}
		for (size_t ai = 0; ai < mActive.size(); )
		{
			int index = mActive[ai];
			Voice &v = mVoices[index];
			if (v.flags & VOICE_FADING)
			{
				ai++;
				continue;
			}
			bool stays = releaseKeepsVoice(v);
			releaseVoice(index);
			if (stays)
				ai++;
		}
	}

	void MidiSynthInstance::reset()
	{
		std::lock_guard<std::mutex> lock(mLock);
		for (int i = 0; i < CHANNEL_COUNT; i++)
		{
			mChannelState[i].bank = 0;
			mChannelState[i].program = 0;
			mChannelState[i].volume = 127;
			mChannelState[i].expression = 127;
			mChannelState[i].pan = 64;
			mChannelState[i].bend = 0;
			mChannelState[i].sustain = 0;
		}
		killAllLocked();
	}

	void MidiSynthInstance::killAllLocked()
	{
		for (size_t i = 0; i < mActive.size(); i++)
		{
			Voice &v = mVoices[mActive[i]];
			v.flags = 0;
			v.activePos = -1;
		}
		mActive.clear();
		mFreeSlots.clear();
		for (int i = (int)mVoices.size() - 1; i >= 0; i--)
			mFreeSlots.push_back(i);
		mActiveVoices = 0;
	}

	unsigned int MidiSynthInstance::getActiveVoiceCount()
	{
		// Count on demand; the cached value is only refreshed while mixing.
		std::lock_guard<std::mutex> lock(mLock);
		mActiveVoices = (unsigned int)mActive.size();
		return mActiveVoices;
	}

	void MidiSynthInstance::sendMessage(unsigned int aPackedMessage)
	{
		unsigned char status = (unsigned char)(aPackedMessage & 0xFF);
		if ((status & 0x80) == 0)
			return;

		unsigned char channel = (unsigned char)(status & 0x0F);
		unsigned char command = (unsigned char)(status & 0xF0);
		unsigned char data1 = (unsigned char)((aPackedMessage >> 8) & 0x7F);
		unsigned char data2 = (unsigned char)((aPackedMessage >> 16) & 0x7F);

		switch (command)
		{
		case 0x80: noteOff(channel, data1); break;
		case 0x90: noteOn(channel, data1, data2); break;
		case 0xA0: break; // polyphonic aftertouch, not modelled
		case 0xB0: controlChange(channel, data1, data2); break;
		case 0xC0: programChange(channel, channel == DRUM_CHANNEL ? DRUM_BANK : mChannelState[channel].bank, data1); break;
		case 0xD0: break; // channel aftertouch, not modelled
		case 0xE0:
		{
			int value = ((int)data1 | ((int)data2 << 7)) - 8192;
			pitchBend(channel, value);
			break;
		}
		default:
			break;
		}
	}

	unsigned int MidiSynthInstance::getAudio(float *aBuffer, unsigned int aSamplesToRead, unsigned int aBufferSize)
	{
		// SoLoud mixes in planar buffers: channel c starts at aBuffer + c * aBufferSize.
		// (see WavInstance::getAudio and the resampler calls in Soloud::mixBus_internal)
		const unsigned int channels = mChannels > 0 ? mChannels : 2;
		const unsigned int stride = aBufferSize > 0 ? aBufferSize : aSamplesToRead;
		const bool mono = channels < 2;

		for (unsigned int c = 0; c < channels; c++)
		{
			float *out = aBuffer + c * stride;
			for (unsigned int s = 0; s < aSamplesToRead; s++)
				out[s] = 0.0f;
		}

		std::lock_guard<std::mutex> lock(mLock);

		SoundFont *sf = mParent ? mParent->getSoundFont() : 0;
		if (sf == 0 || !sf->loaded())
			return aSamplesToRead;

		const short *samples = sf->getSampleData();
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
				if (v.zone == 0)
				{
					deactivateVoiceLocked(index);
					continue;
				}

				// Volume envelope: delay, linear attack, hold, exponential
				// decay, sustain, exponential release.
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
						deactivateVoiceLocked(index);
						continue;
					}
					break;
				default:
					deactivateVoiceLocked(index);
					continue;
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
					deactivateVoiceLocked(index);
					continue;
				}

				int sampleIndex = (int)v.pos;
				float frac = (float)(v.pos - (double)sampleIndex);
				const short *base = samples + z.sampleOffset;
				float a = (float)base[(size_t)sampleIndex * z.stride] * (1.0f / 32768.0f);
				float b = (sampleIndex + 1 < z.sampleFrames) ?
					(float)base[(size_t)(sampleIndex + 1) * z.stride] * (1.0f / 32768.0f) : a;
				float value = a + (b - a) * frac;

				v.pos += v.step;

				float sample = value * v.env;
				left += sample * v.leftGain;
				right += sample * v.rightGain;
				ai++;
			}

			// Leave the level unclipped; SoLoud limits or clips the mix.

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

		mActiveVoices = (unsigned int)mActive.size();
		return aSamplesToRead;
	}

	bool MidiSynthInstance::hasEnded()
	{
		// A synth is a permanent voice; it plays silence when idle.
		return false;
	}

	// ------------------------------------------------------------------
	// Source
	// ------------------------------------------------------------------

	MidiSynth::MidiSynth()
	{
		mBaseSamplerate = 48000;
		mChannels = 2;
		mVolume = 1.0f;
		mSoundFont = 0;
		mInstance = 0;
		mVoicePolicy = VOICE_POLICY_SKIP;
		mVoiceLimit = MidiSynthInstance::DEFAULT_VOICE_LIMIT;
		mStealScanLimit = 6;
		mAttackOverride = -1.0f;
		mDecayOverride = -1.0f;
		mSustainOverride = -1.0f;
		mReleaseOverride = -1.0f;
	}

	MidiSynth::~MidiSynth()
	{
		stop();
		mInstance = 0;
	}

	AudioSourceInstance *MidiSynth::createInstance()
	{
		mInstance = new MidiSynthInstance(this);
		mInstance->setVoicePolicy(mVoicePolicy);
		mInstance->setVoiceLimit(mVoiceLimit);
		mInstance->setStealScanLimit(mStealScanLimit);
		mInstance->setEnvelopeOverrides(mAttackOverride, mDecayOverride, mSustainOverride, mReleaseOverride);
		return mInstance;
	}

	void MidiSynth::setVoicePolicy(int aPolicy)
	{
		mVoicePolicy = aPolicy;
		if (mInstance)
			mInstance->setVoicePolicy(aPolicy);
	}

	int MidiSynth::getVoicePolicy()
	{
		return mInstance ? mInstance->getVoicePolicy() : mVoicePolicy;
	}

	void MidiSynth::setVoiceLimit(int aLimit)
	{
		if (aLimit < 1)
			aLimit = 1;
		mVoiceLimit = aLimit;
		if (mInstance)
			mInstance->setVoiceLimit(aLimit);
	}

	int MidiSynth::getVoiceLimit()
	{
		return mInstance ? mInstance->getVoiceLimit() : mVoiceLimit;
	}

	void MidiSynth::setStealScanLimit(int aLimit)
	{
		if (aLimit < 1)
			aLimit = 1;
		mStealScanLimit = aLimit;
		if (mInstance)
			mInstance->setStealScanLimit(aLimit);
	}

	int MidiSynth::getStealScanLimit()
	{
		return mInstance ? mInstance->getStealScanLimit() : mStealScanLimit;
	}

	void MidiSynth::setEnvelopeOverrides(float aAttack, float aDecay, float aSustain, float aRelease)
	{
		mAttackOverride = aAttack;
		mDecayOverride = aDecay;
		mSustainOverride = aSustain;
		mReleaseOverride = aRelease;
		if (mInstance)
			mInstance->setEnvelopeOverrides(aAttack, aDecay, aSustain, aRelease);
	}

	unsigned int MidiSynth::getInstanceVoiceCount()
	{
		return mInstance ? mInstance->getActiveVoiceCount() : 0;
	}

	result MidiSynth::setSoundFont(SoundFont *aSoundFont)
	{
		if (aSoundFont == 0)
			return INVALID_PARAMETER;
		if (!aSoundFont->loaded())
			return FILE_LOAD_FAILED;

		if (mInstance)
			mInstance->allNotesOff(true);
		mSoundFont = aSoundFont;
		return SO_NO_ERROR;
	}

	void MidiSynth::setSamplerate(float aSamplerate)
	{
		if (aSamplerate <= 0)
			return;
		mBaseSamplerate = aSamplerate;
		if (mInstance)
		{
			mInstance->mBaseSamplerate = aSamplerate;
			// Retune voices that are already sounding, in case the backend rate
			// turned out different from what was asked for.
			mInstance->setSamplerate(aSamplerate);
		}
	}

	void MidiSynth::sendMessage(unsigned int aPackedMessage)
	{
		if (mInstance)
			mInstance->sendMessage(aPackedMessage);
	}

	void MidiSynth::noteOn(int aChannel, int aNote, int aVelocity)
	{
		if (mInstance)
			mInstance->noteOn(aChannel, aNote, aVelocity);
	}

	void MidiSynth::noteOff(int aChannel, int aNote)
	{
		if (mInstance)
			mInstance->noteOff(aChannel, aNote);
	}

	void MidiSynth::programChange(int aChannel, int aBank, int aProgram)
	{
		if (mInstance)
			mInstance->programChange(aChannel, aBank, aProgram);
	}

	void MidiSynth::controlChange(int aChannel, int aController, int aValue)
	{
		if (mInstance)
			mInstance->controlChange(aChannel, aController, aValue);
	}

	void MidiSynth::pitchBend(int aChannel, int aValue)
	{
		if (mInstance)
			mInstance->pitchBend(aChannel, aValue);
	}

	void MidiSynth::allNotesOff(bool aHard)
	{
		if (mInstance)
			mInstance->allNotesOff(aHard);
	}

	void MidiSynth::reset()
	{
		if (mInstance)
			mInstance->reset();
	}
};
