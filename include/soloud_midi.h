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

#ifndef SOLOUD_MIDI_H
#define SOLOUD_MIDI_H

#include <mutex>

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
		// Cut the voice that has been sounding for the longest time.
		VOICE_POLICY_STEAL_OLDEST = 1,
		// Cut the quietest voice.
		VOICE_POLICY_STEAL_QUIETEST = 2
	};

	// Polyphonic MIDI synthesizer audio source.
	//
	// It renders the zones of a SoundFont (see soloud_soundfont.h) and takes
	// live MIDI events, so it can be driven by anything: a MIDI file player,
	// a keyboard, or an API that receives packed short messages (such as KDMAPI
	// in demos/kdmapi).
	//
	// The soundfont is not owned by the synth; load one SoundFont object and
	// share it between synth instances.
	class MidiSynthInstance : public AudioSourceInstance
	{
	public:
		enum
		{
			MAX_VOICES = 1024,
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
		struct Voice
		{
			bool active;
			bool held;			// note off received, sustain pedal is down
			int channel;
			int note;
			const SoundFont::Zone *zone;
			double pos;			// position in sample frames
			double step;		// frames per output sample
			int stage;			// 0 idle, 1 attack, 2 hold, 3 decay, 4 sustain, 5 release
			unsigned long long startOrder;
			float env;
			float attackInc;
			double holdRemaining;
			float decayInc;
			float releaseInc;
			float sustainLevel;
			float velocityGain;
			float leftGain;
			float rightGain;
		};

		struct Channel
		{
			int bank;
			int program;
			float volume;		// CC7
			float expression;	// CC11
			float pan;			// CC10, -1..1
			int bend;			// -8192..8191
			bool sustain;		// CC64
		};

		void noteOnLocked(int aChannel, int aNote, int aVelocity);
		void noteOffLocked(int aChannel, int aNote);
		void controlChangeLocked(int aChannel, int aController, int aValue);
		void releaseVoice(Voice &aVoice);
		void killAllLocked();
		void releaseHeldNotesLocked(int aChannel);
		void updateChannelGains(int aChannel);
		Voice *allocateVoice(unsigned long long aSkipFromOrder);
		int resolvePreset(int aChannel);
		void updateVoiceStepLocked(Voice &aVoice);

		MidiSynth *mParent;
		Voice mVoices[MAX_VOICES];
		Channel mChannelState[CHANNEL_COUNT];
		std::mutex mLock;
		unsigned int mActiveVoices;
		int mVoicePolicy;
		unsigned long long mVoiceOrder;

	public:
		// Changing the samplerate retunes voices that are already sounding.
		void setSamplerate(float aSamplerate);
		// See VOICE_POLICY.
		void setVoicePolicy(int aPolicy);
		int getVoicePolicy();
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
		// Number of voices currently sounding in the played instance, for diagnostics.
		unsigned int getInstanceVoiceCount();

	private:
		SoundFont *mSoundFont;
		MidiSynthInstance *mInstance;
		int mVoicePolicy;
	};
};

#endif
