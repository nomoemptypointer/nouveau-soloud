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

#ifndef SOLOUD_MIDI_H
#define SOLOUD_MIDI_H

#include <mutex>
#include <vector>

#include "soloud.h"
#include "soloud_audiosource.h"
#include "soloud_soundfont.h"

namespace SoLoud
{
	class MidiSynth;

	// What the synth does when every voice slot is busy.
	enum VOICE_POLICY
	{
		// Ignore the new note (default).
		VOICE_POLICY_SKIP = 0,
		// Steal like umix's VoiceHandler, tuned for dense black MIDI: scan a few
		// active voices round-robin (see setStealScanLimit, default 6). A
		// released voice loses to any active voice; among released voices the
		// lowest envelope * volume goes first, and among active voices the
		// lowest velocity * volume goes first (ties go to the oldest). The
		// stolen voice fades out over a few milliseconds instead of cutting.
		VOICE_POLICY_STEAL_OLDEST = 1,
		// Cut the quietest voice.
		VOICE_POLICY_STEAL_QUIETEST = 2
	};

	

	inline int midiToQ15(float aValue)
	{
		float scaled = aValue * 32768.0f;
		return (int)(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
	}

	// Polyphonic MIDI synthesizer audio source.
	//
	// It renders the zones of a SoundFont (see soloud_soundfont.h) and takes
	// live MIDI events, so it can be driven by anything: a MIDI file player,
	// a keyboard, or an API that receives packed short messages (such as KDMAPI
	// in demos/kdmapi).
	//
	// The soundfont is not owned by the synth; load one SoundFont object and
	// share it between synth instances.
	//
	// The volume envelope follows the SoundFont ADSR values: a linear attack, an
	// exponential decay, the sustain level, and an exponential release. Delay
	// and hold stages are also honored. The four stages can be overridden for
	// the whole synth with setEnvelopeOverrides().
	class MidiSynthInstance : public AudioSourceInstance
	{
	public:
		enum
		{
			// Voices are shared by all 16 channels; the default limit is one
			// million sounding voices per synth instance.
			DEFAULT_VOICE_LIMIT = 1000000,
			CHANNEL_COUNT = 16,
			// General MIDI percussion channel, zero based.
			DRUM_CHANNEL = 9,
			// Percussion presets live in soundfont bank 128.
			DRUM_BANK = 128
		};

		MidiSynthInstance(MidiSynth *aParent);

		virtual unsigned int getAudio(float *aBuffer, unsigned int aSamplesToRead, unsigned int aBufferSize);
		virtual bool hasEnded();

		// All of these may be called from another thread than the mixer.
		void sendMessage(unsigned int aPackedMessage);
		void noteOn(int aChannel, int aNote, int aVelocity);
		void noteOff(int aChannel, int aNote);
		void programChange(int aChannel, int aBank, int aProgram);
		void controlChange(int aChannel, int aController, int aValue);
		void pitchBend(int aChannel, int aValue);
		void allNotesOff(bool aHard);
		void reset();
		unsigned int getActiveVoiceCount();

	private:
		enum
		{
			STAGE_IDLE = 0,
			STAGE_DELAY = 1,
			STAGE_ATTACK = 2,
			STAGE_HOLD = 3,
			STAGE_DECAY = 4,
			STAGE_SUSTAIN = 5,
			STAGE_RELEASE = 6
		};

		// Voice flags stored in Voice::flags.
		enum
		{
			VOICE_ACTIVE = 1,
			VOICE_HELD = 2,
			VOICE_FADING = 4		// stolen; fades out quickly and does not count toward the limit
		};

		// Compact voice record (80 bytes on 64-bit targets): small fields are
		// bytes and the fields are ordered to avoid padding.
		struct Voice
		{
			double pos;					// position in sample frames
			double step;				// frames per output sample
			const SoundFont::Zone *zone;
			unsigned long long startOrder;
			float env;
			float attackInc;
			float holdRemaining;		// samples
			float delayRemaining;		// samples
			float decayMul;				// per-sample exponential decay factor; 0 = no decay
			float releaseMul;			// per-sample exponential release factor
			float sustainLevel;
			float leftGain;
			float rightGain;
			int leftGainQ15;
			int rightGainQ15;
			int activePos;				// index in mActive while active
			unsigned char channel;		// 0..15
			unsigned char note;			// 0..127
			unsigned char velocity;		// 0..127
			unsigned char stage;			// see STAGE_* above
			unsigned char flags;			// VOICE_ACTIVE | VOICE_HELD
		};

		// Compact per-channel state: values are kept as the MIDI bytes they
		// come from and converted to floats only when gains are computed.
		struct Channel
		{
			unsigned short bank;		// 0..16383
			short bend;				// -8192..8191
			unsigned char program;		// 0..127
			unsigned char volume;		// CC7, 0..127
			unsigned char expression;	// CC11, 0..127
			unsigned char pan;			// CC10, 0..127, 64 = center
			unsigned char sustain;		// CC64, 0 or 1
		};

		void noteOnLocked(unsigned char aChannel, unsigned char aNote, unsigned char aVelocity);
		void noteOffLocked(unsigned char aChannel, unsigned char aNote);
		void controlChangeLocked(unsigned char aChannel, unsigned char aController, unsigned char aValue);
		void releaseVoice(int aIndex);
		bool releaseKeepsVoice(const Voice &aVoice) const;
		void deactivateVoiceLocked(int aIndex);
		void killAllLocked();
		void releaseHeldNotesLocked(unsigned char aChannel);
		void updateChannelGains(unsigned char aChannel);
		int allocateVoice(unsigned long long aSkipFromOrder);
		int findVoiceToSteal();
		unsigned long long voiceStealScore(const Voice &aVoice) const;
		void fadeVoiceOutLocked(int aIndex);
		int resolvePreset(unsigned char aChannel);
		void updateVoiceStepLocked(Voice &aVoice);
		bool advanceVoiceLocked(int aIndex, const short *aSamples, int &aSampleA, int &aSampleB, unsigned int &aFracQ16)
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
			const short *p = base + (size_t)sampleIndex * z.stride;
			aSampleA = *p;
			aSampleB = (sampleIndex + 1 < z.sampleFrames) ? *(p + z.stride) : aSampleA;
			aFracQ16 = fracQ16;

			v.pos += v.step;
			return true;
		}
		void mixVoicesFloatLocked(float *aBuffer, unsigned int aSamplesToRead, unsigned int aBufferSize, const short *aSamples);
		void mixVoicesIntLocked(float *aBuffer, unsigned int aSamplesToRead, unsigned int aBufferSize, const short *aSamples);
		void mixVoicesInt32Locked(float *aBuffer, unsigned int aSamplesToRead, unsigned int aBufferSize, const short *aSamples);

		MidiSynth *mParent;
		// Voices are allocated on demand, up to mVoiceLimit sounding at once
		// across all channels. The free list makes slot reuse cheap, and the
		// active list keeps mixing and stealing proportional to sounding notes,
		// not to the voice limit.
		std::vector<Voice> mVoices;
		std::vector<int> mActive;
		std::vector<int> mFreeSlots;
		Channel mChannelState[CHANNEL_COUNT];
		std::mutex mLock;
		unsigned int mActiveVoices;
		int mVoicePolicy;
		int mVoiceLimit;
		int mStealScanLimit;		// active voices checked per steal (umix default 6)
		int mMixer;
		int mNextStealSearchIndex;
		unsigned long long mVoiceOrder;
		float mAttackOverride;	// seconds, < 0 = use the SoundFont value
		float mDecayOverride;	// seconds, < 0 = use the SoundFont value
		float mSustainOverride;	// linear 0..1, < 0 = use the SoundFont value
		float mReleaseOverride;	// seconds, < 0 = use the SoundFont value

	public:
		// Changing the samplerate retunes voices that are already sounding.
		void setSamplerate(float aSamplerate);
		// See VOICE_POLICY.
		void setVoicePolicy(int aPolicy);
		int getVoicePolicy();
		// Maximum sounding voices for this instance, shared by every channel.
		// Default is DEFAULT_VOICE_LIMIT (1000000). Values below 1 become 1.
		void setVoiceLimit(int aLimit);
		int getVoiceLimit();
		// How many active voices the oldest/umix steal policy scans per steal.
		// Default 6, like umix's VoiceHandler.StealScanLimit. Values below 1
		// become 1.
		void setStealScanLimit(int aLimit);
		int getStealScanLimit();
		// Mixer used by getAudio: MIXER_FLOAT (default), MIXER_INT, or MIXER_INT32.
		void setMixer(int aMixer);
		int getMixer();
		// Override the SoundFont ADSR. Pass a negative value to keep the
		// SoundFont value for that stage. Sustain is linear 0..1; times are in
		// seconds. Decay and release are exponential.
		void setEnvelopeOverrides(float aAttack, float aDecay, float aSustain, float aRelease);
	};

	class MidiSynth : public AudioSource
	{
	public:
		MidiSynth();
		virtual ~MidiSynth();
		virtual AudioSourceInstance *createInstance();

		// The soundfont is referenced, not copied, and must outlive the synth.
		result setSoundFont(SoundFont *aSoundFont);
		SoundFont *getSoundFont() { return mSoundFont; }

		// Call before playing, with the samplerate Soloud was initialized with.
		// Safe to call later too: live voices are retuned.
		void setSamplerate(float aSamplerate);

		MidiSynthInstance *getInstance() { return mInstance; }
		// Forget the instance, so the source can be reused after Soloud::deinit().
		void detachInstance() { mInstance = 0; }

		void sendMessage(unsigned int aPackedMessage);
		void noteOn(int aChannel, int aNote, int aVelocity);
		void noteOff(int aChannel, int aNote);
		void programChange(int aChannel, int aBank, int aProgram);
		void controlChange(int aChannel, int aController, int aValue);
		void pitchBend(int aChannel, int aValue);
		void allNotesOff(bool aHard = false);
		void reset();

		// See VOICE_POLICY. SKIP by default, so nothing is cut unless asked.
		void setVoicePolicy(int aPolicy);
		int getVoicePolicy();
		// Maximum sounding voices for the played instance, shared by every
		// channel. Default is MidiSynthInstance::DEFAULT_VOICE_LIMIT (1000000).
		void setVoiceLimit(int aLimit);
		int getVoiceLimit();
		// See MidiSynthInstance::setStealScanLimit. Default 6.
		void setStealScanLimit(int aLimit);
		int getStealScanLimit();
		// See MidiSynthInstance::setMixer. Default MIXER_FLOAT.
		void setMixer(int aMixer);
		int getMixer();
		// Override the SoundFont ADSR; negative values keep the SoundFont value.
		void setEnvelopeOverrides(float aAttack, float aDecay, float aSustain, float aRelease);
		// Number of voices currently sounding in the played instance, for diagnostics.
		unsigned int getInstanceVoiceCount();

	private:
		SoundFont *mSoundFont;
		MidiSynthInstance *mInstance;
		int mVoicePolicy;
		int mVoiceLimit;
		int mStealScanLimit;
		int mMixer;
		float mAttackOverride;
		float mDecayOverride;
		float mSustainOverride;
		float mReleaseOverride;
	};
};

#endif
