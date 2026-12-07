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

#include "soloud_midi.h"

namespace SoLoud
{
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
		memset(mVoices, 0, sizeof(mVoices));
		memset(mChannelState, 0, sizeof(mChannelState));
		for (int i = 0; i < CHANNEL_COUNT; i++)
		{
			mChannelState[i].bank = 0;
			mChannelState[i].program = 0;
			mChannelState[i].volume = 1.0f;
			mChannelState[i].expression = 1.0f;
			mChannelState[i].pan = 0.0f;
			mChannelState[i].bend = 0;
			mChannelState[i].sustain = false;
		}
		mActiveVoices = 0;
		mVoicePolicy = VOICE_POLICY_SKIP;
		mVoiceOrder = 0;
	}

	MidiSynthInstance::Voice *MidiSynthInstance::allocateVoice(unsigned long long aSkipFromOrder)
	{
		for (int i = 0; i < MAX_VOICES; i++)
		{
			if (!mVoices[i].active)
				return &mVoices[i];
		}

		// All voices are busy: honor the policy.
		if (mVoicePolicy == VOICE_POLICY_SKIP)
			return 0;

		Voice *victim = &mVoices[0];
		if (mVoicePolicy == VOICE_POLICY_STEAL_OLDEST)
		{
			unsigned long long oldest = mVoices[0].startOrder;
			for (int i = 1; i < MAX_VOICES; i++)
			{
				if (mVoices[i].startOrder < oldest)
				{
					oldest = mVoices[i].startOrder;
					victim = &mVoices[i];
				}
			}
		}
		else
		{
			float lowest = 1e9f;
			for (int i = 0; i < MAX_VOICES; i++)
			{
				// Never steal a voice this note-on just started: a fresh voice is
				// the quietest thing around and would cut its own layer.
				if (mVoices[i].startOrder >= aSkipFromOrder)
					continue;
				float level = mVoices[i].env * (mVoices[i].leftGain + mVoices[i].rightGain);
				if (level < lowest)
				{
					lowest = level;
					victim = &mVoices[i];
				}
			}
		}

		// The stolen voice is cut immediately; its slot is reused for the new note.
		victim->active = false;
		return victim;
	}

	void MidiSynthInstance::updateVoiceStepLocked(Voice &aVoice)
	{
		if (aVoice.zone == 0)
			return;

		float samplerate = mSamplerate > 0 ? mSamplerate : 48000.0f;
		int bend = (aVoice.channel >= 0 && aVoice.channel < CHANNEL_COUNT) ? mChannelState[aVoice.channel].bend : 0;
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
		for (int i = 0; i < MAX_VOICES; i++)
		{
			if (mVoices[i].active)
				updateVoiceStepLocked(mVoices[i]);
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

	int MidiSynthInstance::resolvePreset(int aChannel)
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

	void MidiSynthInstance::updateChannelGains(int aChannel)
	{
		if (aChannel < 0 || aChannel >= CHANNEL_COUNT)
			return;

		Channel &ch = mChannelState[aChannel];
		float gain = ch.volume * ch.expression;

		for (int i = 0; i < MAX_VOICES; i++)
		{
			Voice &v = mVoices[i];
			if (!v.active || v.channel != aChannel)
				continue;

			float pan = midiClamp(ch.pan + (v.zone ? v.zone->pan : 0.0f), -1.0f, 1.0f);
			float voiceGain = v.velocityGain * gain * (v.zone ? v.zone->gain : 1.0f);
			v.leftGain = (float)sqrt((1.0f - pan) * 0.5f) * voiceGain;
			v.rightGain = (float)sqrt((1.0f + pan) * 0.5f) * voiceGain;
		}
	}

	void MidiSynthInstance::noteOnLocked(int aChannel, int aNote, int aVelocity)
	{
		if (aChannel < 0 || aChannel >= CHANNEL_COUNT)
			return;
		if (aNote < 0 || aNote > 127)
			return;

		if (aVelocity <= 0)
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
		float velocityGain = velocityToGain(aVelocity);
		unsigned long long noteStartOrder = mVoiceOrder; // +-2 semitones

		for (int i = 0; i < preset->zoneCount; i++)
		{
			const SoundFont::Zone &z = zones[preset->firstZone + i];
			if (aNote < z.lowKey || aNote > z.highKey)
				continue;
			if (aVelocity < z.lowVelocity || aVelocity > z.highVelocity)
				continue;

			Voice *allocated = allocateVoice(noteStartOrder);
			if (allocated == 0)
				return; // voices are full and the policy says not to steal
			Voice &v = *allocated;
			memset(&v, 0, sizeof(Voice));

			v.active = true;
			v.held = false;
			v.channel = aChannel;
			v.note = aNote;
			v.zone = &z;
			v.startOrder = mVoiceOrder++;
			updateVoiceStepLocked(v);
			v.pos = 0.0;
			v.env = 0.0f;
			v.sustainLevel = z.sustain;
			v.attackInc = z.attack > 0.0f ? 1.0f / (z.attack * samplerate) : 1.0f;
			v.holdRemaining = (double)z.hold * samplerate;
			v.decayInc = z.decay > 0.0f ? (1.0f - z.sustain) / (z.decay * samplerate) : 1.0f;
			v.releaseInc = z.release > 0.0f ? 1.0f / (z.release * samplerate) : 1.0f;

			if (z.attack > 0.0f)
				v.stage = 1;
			else if (z.hold > 0.0f)
			{
				v.stage = 2;
				v.env = 1.0f;
			}
			else if (z.decay > 0.0f && z.sustain < 1.0f)
			{
				v.stage = 3;
				v.env = 1.0f;
			}
			else
			{
				v.stage = 4;
				v.env = z.sustain;
			}

			float pan = midiClamp(ch.pan + z.pan, -1.0f, 1.0f);
			v.velocityGain = velocityGain;
			float gain = velocityGain * ch.volume * ch.expression * z.gain;
			v.leftGain = (float)sqrt((1.0f - pan) * 0.5f) * gain;
			v.rightGain = (float)sqrt((1.0f + pan) * 0.5f) * gain;
		}
	}

	void MidiSynthInstance::releaseVoice(Voice &aVoice)
	{
		if (!aVoice.active)
			return;
		aVoice.stage = 5;
		aVoice.held = false;
		float samplerate = mSamplerate > 0 ? mSamplerate : 48000.0f;
		float release = aVoice.zone ? aVoice.zone->release : 0.0f;
		if (release <= 0.0f)
		{
			aVoice.env = 0.0f;
			aVoice.active = false;
			return;
		}
		aVoice.releaseInc = aVoice.env / (release * samplerate);
	}

	void MidiSynthInstance::noteOffLocked(int aChannel, int aNote)
	{
		bool sustained = aChannel >= 0 && aChannel < CHANNEL_COUNT && mChannelState[aChannel].sustain;
		for (int i = 0; i < MAX_VOICES; i++)
		{
			Voice &v = mVoices[i];
			if (!v.active || v.channel != aChannel || v.note != aNote)
				continue;
			if (sustained)
				v.held = true;
			else
				releaseVoice(v);
		}
	}

	void MidiSynthInstance::releaseHeldNotesLocked(int aChannel)
	{
		for (int i = 0; i < MAX_VOICES; i++)
		{
			Voice &v = mVoices[i];
			if (v.active && v.held && v.channel == aChannel)
				releaseVoice(v);
		}
	}

	void MidiSynthInstance::controlChangeLocked(int aChannel, int aController, int aValue)
	{
		if (aChannel < 0 || aChannel >= CHANNEL_COUNT)
			return;

		Channel &ch = mChannelState[aChannel];
		switch (aController)
		{
		case 0: // bank select (MSB)
			ch.bank = (ch.bank & 0x7F) | ((aValue & 0x7F) << 7);
			break;
		case 32: // bank select (LSB)
			ch.bank = (ch.bank & (0x7F << 7)) | (aValue & 0x7F);
			break;
		case 7:
			ch.volume = midiClamp(aValue / 127.0f, 0.0f, 1.0f);
			updateChannelGains(aChannel);
			break;
		case 10:
			ch.pan = midiClamp((aValue - 64) / 63.0f, -1.0f, 1.0f);
			updateChannelGains(aChannel);
			break;
		case 11:
			ch.expression = midiClamp(aValue / 127.0f, 0.0f, 1.0f);
			updateChannelGains(aChannel);
			break;
		case 64:
			ch.sustain = aValue >= 64;
			if (!ch.sustain)
				releaseHeldNotesLocked(aChannel);
			break;
		case 120: // all sound off
			for (int i = 0; i < MAX_VOICES; i++)
			{
				Voice &v = mVoices[i];
				if (v.active && v.channel == aChannel)
				{
					v.env = 0.0f;
					v.active = false;
				}
			}
			break;
		case 121: // reset all controllers
			ch.volume = 1.0f;
			ch.expression = 1.0f;
			ch.pan = 0.0f;
			ch.bend = 0;
			ch.sustain = false;
			releaseHeldNotesLocked(aChannel);
			updateChannelGains(aChannel);
			break;
		case 123: // all notes off
			for (int i = 0; i < MAX_VOICES; i++)
			{
				Voice &v = mVoices[i];
				if (v.active && v.channel == aChannel)
					releaseVoice(v);
			}
			break;
		default:
			break;
		}
	}

	void MidiSynthInstance::noteOn(int aChannel, int aNote, int aVelocity)
	{
		std::lock_guard<std::mutex> lock(mLock);
		noteOnLocked(aChannel, aNote, aVelocity);
	}

	void MidiSynthInstance::noteOff(int aChannel, int aNote)
	{
		std::lock_guard<std::mutex> lock(mLock);
		noteOffLocked(aChannel, aNote);
	}

	void MidiSynthInstance::programChange(int aChannel, int aBank, int aProgram)
	{
		std::lock_guard<std::mutex> lock(mLock);
		if (aChannel < 0 || aChannel >= CHANNEL_COUNT)
			return;
		mChannelState[aChannel].bank = aBank;
		mChannelState[aChannel].program = aProgram & 0x7F;
	}

	void MidiSynthInstance::controlChange(int aChannel, int aController, int aValue)
	{
		std::lock_guard<std::mutex> lock(mLock);
		controlChangeLocked(aChannel, aController, aValue);
	}

	void MidiSynthInstance::pitchBend(int aChannel, int aValue)
	{
		std::lock_guard<std::mutex> lock(mLock);
		if (aChannel < 0 || aChannel >= CHANNEL_COUNT)
			return;

		mChannelState[aChannel].bend = aValue;

		// Retune the voices that are already sounding.
		for (int i = 0; i < MAX_VOICES; i++)
		{
			Voice &v = mVoices[i];
			if (v.active && v.channel == aChannel)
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
		for (int i = 0; i < MAX_VOICES; i++)
		{
			if (mVoices[i].active)
				releaseVoice(mVoices[i]);
		}
	}

	void MidiSynthInstance::reset()
	{
		std::lock_guard<std::mutex> lock(mLock);
		for (int i = 0; i < CHANNEL_COUNT; i++)
		{
			mChannelState[i].bank = 0;
			mChannelState[i].program = 0;
			mChannelState[i].volume = 1.0f;
			mChannelState[i].expression = 1.0f;
			mChannelState[i].pan = 0.0f;
			mChannelState[i].bend = 0;
			mChannelState[i].sustain = false;
		}
		killAllLocked();
	}

	void MidiSynthInstance::killAllLocked()
	{
		memset(mVoices, 0, sizeof(mVoices));
		mActiveVoices = 0;
	}

	unsigned int MidiSynthInstance::getActiveVoiceCount()
	{
		// Count on demand; the cached value is only refreshed while mixing.
		std::lock_guard<std::mutex> lock(mLock);
		unsigned int active = 0;
		for (int i = 0; i < MAX_VOICES; i++)
		{
			if (mVoices[i].active)
				active++;
		}
		mActiveVoices = active;
		return active;
	}

	void MidiSynthInstance::sendMessage(unsigned int aPackedMessage)
	{
		int status = (int)(aPackedMessage & 0xFF);
		if ((status & 0x80) == 0)
			return;

		int channel = status & 0x0F;
		int command = status & 0xF0;
		int data1 = (int)((aPackedMessage >> 8) & 0x7F);
		int data2 = (int)((aPackedMessage >> 16) & 0x7F);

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
			int value = (data1 | (data2 << 7)) - 8192;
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

			for (int i = 0; i < MAX_VOICES; i++)
			{
				Voice &v = mVoices[i];
				if (!v.active || v.zone == 0)
					continue;

				// Volume envelope.
				switch (v.stage)
				{
				case 1: // attack
					v.env += v.attackInc;
					if (v.env >= 1.0f)
					{
						v.env = 1.0f;
						if (v.holdRemaining > 0.0) v.stage = 2;
						else if (v.decayInc < 1.0f && v.sustainLevel < 1.0f) v.stage = 3;
						else v.stage = 4;
					}
					break;
				case 2: // hold
					v.holdRemaining -= 1.0;
					if (v.holdRemaining <= 0.0)
						v.stage = (v.sustainLevel < 1.0f) ? 3 : 4;
					break;
				case 3: // decay
					v.env -= v.decayInc;
					if (v.env <= v.sustainLevel)
					{
						v.env = v.sustainLevel;
						v.stage = 4;
					}
					break;
				case 4: // sustain
					v.env = v.sustainLevel;
					break;
				case 5: // release
					v.env -= v.releaseInc;
					if (v.env <= 0.0f)
					{
						v.env = 0.0f;
						v.active = false;
						continue;
					}
					break;
				default:
					v.active = false;
					continue;
				}

				const SoundFont::Zone &z = *v.zone;
				bool looping = z.loopMode == 1 || (z.loopMode == 3 && v.stage != 5);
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
					v.active = false;
					continue;
				}

				int index = (int)v.pos;
				float frac = (float)(v.pos - (double)index);
				const short *base = samples + z.sampleOffset;
				float a = (float)base[(size_t)index * z.stride] * (1.0f / 32768.0f);
				float b = (index + 1 < z.sampleFrames) ?
					(float)base[(size_t)(index + 1) * z.stride] * (1.0f / 32768.0f) : a;
				float value = a + (b - a) * frac;

				v.pos += v.step;

				float sample = value * v.env;
				left += sample * v.leftGain;
				right += sample * v.rightGain;
			}

			if (left > 1.0f) left = 1.0f;
			if (left < -1.0f) left = -1.0f;
			if (right > 1.0f) right = 1.0f;
			if (right < -1.0f) right = -1.0f;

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

		unsigned int active = 0;
		for (int i = 0; i < MAX_VOICES; i++)
		{
			if (mVoices[i].active)
				active++;
		}
		mActiveVoices = active;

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
