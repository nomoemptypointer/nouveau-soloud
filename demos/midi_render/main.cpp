/*
SoLoud audio engine - MIDI renderer example

Renders a Standard MIDI File to a WAV file (32-bit float by default, or
16-bit PCM) with SoLoud's SoundFont-driven MidiSynth. It is a small command
line example in the spirit of Keppy's MIDI Converter: give it a MIDI file and
a SoundFont, then choose the sample format, sample rate, gain, tempo, ADSR
envelope, reverb, channels, voice limit and voice policy.

The render is offline. SoLoud runs on the null driver, so the result does not
depend on the speed of the sound card or on real time.

Usage: SoLoud_midi_render <input.mid> <output.wav> --sf2 <file.sf2> [options]
       (run with --help for the full option list)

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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <errno.h>
#include <stdint.h>
#include <time.h>
#include <chrono>

#include <string>
#include <vector>
#include <algorithm>

#include "soloud.h"
#include "soloud_midi.h"
#include "soloud_soundfont.h"
#include "soloud_freeverbfilter.h"

namespace
{
	// Events are handed to the synth at the start of each block of this many
	// samples. 64 samples is 1.3 ms at 48 kHz and keeps dense MIDI files fast.
	const unsigned int RENDER_BLOCK = 64;

	// ------------------------------------------------------------------
	// Options
	// ------------------------------------------------------------------

	struct Options
	{
		Options() :
			rate(48000), channels(2), gain(1.0), tail(3.0), maxSeconds(0.0),
			tempo(1.0), bpm(0.0), transpose(0), reverb(0.0),
			noDrums(false), formatFloat(true), voices(0), stealScan(6),
			attack(-1.0), decay(-1.0), sustain(-1.0), release(-1.0),
			mixer(SoLoud::MIXER_FLOAT),
			policy(SoLoud::VOICE_POLICY_STEAL_OLDEST)
		{
		}

		std::string input;
		std::string output;
		std::string sf2;
		int rate;
		int channels;
		double gain;
		double tail;
		double maxSeconds;
		double tempo;
		double bpm;
		int transpose;
		double reverb;
		bool noDrums;
		bool formatFloat;
		int voices;
		int stealScan;
		double attack;
		double decay;
		double sustain;
		double release;
		int policy;
		int mixer;
		std::vector<int> muteChannels;
		std::vector<int> soloChannels;
		std::vector<int> muteTracks;
		std::vector<int> soloTracks;
	};

	void printUsage(FILE *aOut)
	{
		fprintf(aOut, "SoLoud MIDI renderer example\n\n");
		fprintf(aOut, "Renders a Standard MIDI File to a WAV file with a SoundFont 2 file.\n\n");
		fprintf(aOut, "Usage:\n");
		fprintf(aOut, "  SoLoud_midi_render <input.mid> <output.wav> --sf2 <file.sf2> [options]\n");
		fprintf(aOut, "  SoLoud_midi_render --help\n\n");
		fprintf(aOut, "Output:\n");
		fprintf(aOut, "  --sf2 <path>          SoundFont 2 file (default: SOLOUD_SF2 variable)\n");
		fprintf(aOut, "  --format <fmt>        float (32-bit IEEE, default) or pcm16 (16-bit PCM)\n");
		fprintf(aOut, "  --rate <hz>           Sample rate, 8000-192000 (default 48000)\n");
		fprintf(aOut, "  --channels <1|2>      Mono or stereo output (default 2)\n");
		fprintf(aOut, "  --gain <x>            Output gain, 0-16 (default 1.0)\n");
		fprintf(aOut, "  --tail <seconds>      Render time after the last event, 0-600 (default 3.0)\n");
		fprintf(aOut, "  --max-seconds <s>     Hard limit on render length; 0 is no limit (default 0)\n");
		fprintf(aOut, "  --reverb <amount>     Freeverb room amount, 0-1; 0 is off (default 0)\n\n");
		fprintf(aOut, "Timing and notes:\n");
		fprintf(aOut, "  --tempo <factor>      Speed factor; 2.0 is twice as fast (default 1.0)\n");
		fprintf(aOut, "  --bpm <bpm>           Ignore MIDI tempo and use this tempo; 0 uses MIDI (default 0)\n");
		fprintf(aOut, "  --transpose <n>       Shift pitched channels by -48 to 48 semitones (default 0)\n");
		fprintf(aOut, "  --policy <mode>       Full voice policy: skip, oldest, quietest (default oldest)\n");
		fprintf(aOut, "  --voices <n>          Voice limit shared by all channels, 1-10000000 (default 1000000)\n");
		fprintf(aOut, "  --steal-scan <n>      Voices checked per steal for oldest, 1-1000000 (default 6)\n");
		fprintf(aOut, "  --mixer <mode>        Voice mixer: float (default), int (int64 Q15), or int32 (int32 Q15, saturated)\n");
		fprintf(aOut, "  --attack <s>          Override SoundFont attack, 0-60 s (default: SoundFont)\n");
		fprintf(aOut, "  --decay <s>           Override SoundFont decay, 0-60 s, exponential (default: SoundFont)\n");
		fprintf(aOut, "  --sustain <level>     Override SoundFont sustain level, 0-1 (default: SoundFont)\n");
		fprintf(aOut, "  --release <s>         Override SoundFont release, 0-60 s, exponential (default: SoundFont)\n");
		fprintf(aOut, "  --no-drums            Mute MIDI channel 10 (drums)\n");
		fprintf(aOut, "  --mute-ch <list>      Mute channels, numbered 1-16 (repeatable)\n");
		fprintf(aOut, "  --solo-ch <list>      Play only these channels (repeatable)\n");
		fprintf(aOut, "  --mute-track <list>   Mute tracks, numbered from 1 (repeatable)\n");
		fprintf(aOut, "  --solo-track <list>   Play only these tracks (repeatable)\n\n");
		fprintf(aOut, "Other:\n");
		fprintf(aOut, "  --help, -h            Show this help\n");
		fprintf(aOut, "  --version             Show the SoLoud version\n\n");
		fprintf(aOut, "A list uses commas and ranges, for example 1,3,10-12. Options can also be\n");
		fprintf(aOut, "written as --name=value. Drum channel transpose is ignored. Muted channels and\n");
		fprintf(aOut, "tracks do not play, but tempo events from every track still set the timing.\n\n");
		fprintf(aOut, "Examples:\n");
		fprintf(aOut, "  SoLoud_midi_render song.mid song.wav --sf2 gm.sf2\n");
		fprintf(aOut, "  SoLoud_midi_render song.mid song.wav --sf2 gm.sf2 --rate 44100 --channels 1\n");
		fprintf(aOut, "  SoLoud_midi_render song.mid out16.wav --sf2 gm.sf2 --format pcm16 --voices 512\n");
		fprintf(aOut, "  SoLoud_midi_render song.mid pad.wav --sf2 gm.sf2 --attack 0.05 --release 1.5 --sustain 0.6\n");
		fprintf(aOut, "  SoLoud_midi_render song.mid loud.wav --sf2 gm.sf2 --gain 1.6 --reverb 0.3\n");
		fprintf(aOut, "  SoLoud_midi_render song.mid cut.wav --sf2 gm.sf2 --mute-ch 10 --transpose -12 --tempo 1.25 --max-seconds 30\n\n");
		fprintf(aOut, "Exit status: 0 on success, 1 on a render or file error, 2 on a usage error.\n");
	}

	std::string trim(const std::string &aText)
	{
		size_t start = 0;
		size_t end = aText.size();
		while (start < end && (aText[start] == ' ' || aText[start] == '\t'))
			start++;
		while (end > start && (aText[end - 1] == ' ' || aText[end - 1] == '\t'))
			end--;
		return aText.substr(start, end - start);
	}

	bool equalsIgnoreCase(const std::string &aA, const char *aB)
	{
		size_t i = 0;
		for (; i < aA.size() && aB[i] != 0; i++)
		{
			char x = aA[i];
			char y = aB[i];
			if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
			if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
			if (x != y)
				return false;
		}
		return i == aA.size() && aB[i] == 0;
	}

	bool parseIntInRange(const std::string &aText, int aMin, int aMax, int &aOut)
	{
		if (aText.empty())
			return false;
		char *end = 0;
		errno = 0;
		long value = strtol(aText.c_str(), &end, 10);
		if (errno != 0 || end == aText.c_str() || *end != 0)
			return false;
		if (value < (long)aMin || value > (long)aMax)
			return false;
		aOut = (int)value;
		return true;
	}

	bool parseDoubleValue(const std::string &aText, double &aOut)
	{
		if (aText.empty())
			return false;
		char *end = 0;
		errno = 0;
		double value = strtod(aText.c_str(), &end);
		if (errno != 0 || end == aText.c_str() || *end != 0)
			return false;
		// Catch NaN and infinities without depending on C++11 math helpers.
		if (value != value || value > 1.0e100 || value < -1.0e100)
			return false;
		aOut = value;
		return true;
	}

	// Parses "1,3,10-12" into a sorted vector without duplicates.
	bool parseIntList(const std::string &aText, int aMin, int aMax, std::vector<int> &aOut)
	{
		if (aText.empty())
			return false;

		std::vector<int> values;
		size_t start = 0;
		for (;;)
		{
			size_t comma = aText.find(',', start);
			std::string token = trim(aText.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
			if (token.empty())
				return false;

			size_t dash = token.find('-');
			int lo = 0, hi = 0;
			if (dash == std::string::npos)
			{
				if (!parseIntInRange(token, aMin, aMax, lo))
					return false;
				hi = lo;
			}
			else
			{
				if (token.find('-', dash + 1) != std::string::npos)
					return false;
				if (!parseIntInRange(trim(token.substr(0, dash)), aMin, aMax, lo) ||
					!parseIntInRange(trim(token.substr(dash + 1)), aMin, aMax, hi) ||
					lo > hi)
					return false;
			}

			for (int v = lo; v <= hi; v++)
				values.push_back(v);

			if (comma == std::string::npos)
				break;
			start = comma + 1;
		}

		std::sort(values.begin(), values.end());
		values.erase(std::unique(values.begin(), values.end()), values.end());
		aOut.insert(aOut.end(), values.begin(), values.end());
		return true;
	}

	bool containsValue(const std::vector<int> &aValues, int aValue)
	{
		for (size_t i = 0; i < aValues.size(); i++)
		{
			if (aValues[i] == aValue)
				return true;
		}
		return false;
	}

	// Returns 0 when the options are ready, 1 when --help or --version was
	// handled, and -1 on an error (with a message in aError).
	int parseOptions(int argc, char **argv, Options &aOptions, std::string &aError)
	{
		for (int i = 1; i < argc; i++)
		{
			std::string arg = argv[i];

			if (arg == "--help" || arg == "-h")
			{
				printUsage(stdout);
				return 1;
			}
			if (arg == "--version")
			{
				printf("SoLoud MIDI renderer example (SoLoud %d)\n", SOLOUD_VERSION);
				return 1;
			}
			if (arg == "--")
			{
				for (i++; i < argc; i++)
				{
					if (aOptions.input.empty())
						aOptions.input = argv[i];
					else if (aOptions.output.empty())
						aOptions.output = argv[i];
					else
					{
						aError = "too many file arguments";
						return -1;
					}
				}
				break;
			}

			if (arg.size() > 2 && arg[0] == '-' && arg[1] == '-')
			{
				std::string name = arg;
				std::string value;
				bool hasValue = false;
				size_t equals = arg.find('=');
				if (equals != std::string::npos)
				{
					name = arg.substr(0, equals);
					value = arg.substr(equals + 1);
					hasValue = true;
				}

				if (name == "--no-drums")
				{
					if (hasValue)
					{
						aError = "--no-drums does not take a value";
						return -1;
					}
					aOptions.noDrums = true;
					continue;
				}

				// Fetches "--name value" or the value after '='.
				auto takeValue = [&](std::string &aOut) -> bool
				{
					if (hasValue)
					{
						aOut = value;
						return true;
					}
					if (i + 1 >= argc)
					{
						aError = "option " + name + " needs a value";
						return false;
					}
					aOut = argv[++i];
					return true;
				};

				if (name == "--sf2")
				{
					if (!takeValue(value)) return -1;
					aOptions.sf2 = value;
				}
				else if (name == "--rate")
				{
					if (!takeValue(value)) return -1;
					if (!parseIntInRange(value, 8000, 192000, aOptions.rate))
					{
						aError = "--rate must be an integer from 8000 to 192000";
						return -1;
					}
				}
				else if (name == "--channels")
				{
					if (!takeValue(value)) return -1;
					if (!parseIntInRange(value, 1, 2, aOptions.channels))
					{
						aError = "--channels must be 1 (mono) or 2 (stereo)";
						return -1;
					}
				}
				else if (name == "--gain")
				{
					if (!takeValue(value)) return -1;
					if (!parseDoubleValue(value, aOptions.gain) || aOptions.gain < 0.0 || aOptions.gain > 16.0)
					{
						aError = "--gain must be a number from 0 to 16";
						return -1;
					}
				}
				else if (name == "--tail")
				{
					if (!takeValue(value)) return -1;
					if (!parseDoubleValue(value, aOptions.tail) || aOptions.tail < 0.0 || aOptions.tail > 600.0)
					{
						aError = "--tail must be a number from 0 to 600 seconds";
						return -1;
					}
				}
				else if (name == "--max-seconds")
				{
					if (!takeValue(value)) return -1;
					if (!parseDoubleValue(value, aOptions.maxSeconds) || aOptions.maxSeconds < 0.0 || aOptions.maxSeconds > 1000000.0 ||
						(aOptions.maxSeconds > 0.0 && aOptions.maxSeconds < 0.01))
					{
						aError = "--max-seconds must be 0 (no limit) or from 0.01 to 1000000";
						return -1;
					}
				}
				else if (name == "--reverb")
				{
					if (!takeValue(value)) return -1;
					if (!parseDoubleValue(value, aOptions.reverb) || aOptions.reverb < 0.0 || aOptions.reverb > 1.0)
					{
						aError = "--reverb must be a number from 0 to 1";
						return -1;
					}
				}
				else if (name == "--tempo")
				{
					if (!takeValue(value)) return -1;
					if (!parseDoubleValue(value, aOptions.tempo) || aOptions.tempo < 0.01 || aOptions.tempo > 16.0)
					{
						aError = "--tempo must be a number from 0.01 to 16";
						return -1;
					}
				}
				else if (name == "--bpm")
				{
					if (!takeValue(value)) return -1;
					if (!parseDoubleValue(value, aOptions.bpm) || aOptions.bpm < 0.0 || aOptions.bpm > 1000.0)
					{
						aError = "--bpm must be 0 (use MIDI tempo) or from 0.01 to 1000";
						return -1;
					}
					if (aOptions.bpm > 0.0 && aOptions.bpm < 0.01)
					{
						aError = "--bpm must be 0 (use MIDI tempo) or from 0.01 to 1000";
						return -1;
					}
				}
				else if (name == "--transpose")
				{
					if (!takeValue(value)) return -1;
					if (!parseIntInRange(value, -48, 48, aOptions.transpose))
					{
						aError = "--transpose must be an integer from -48 to 48";
						return -1;
					}
				}
				else if (name == "--policy")
				{
					if (!takeValue(value)) return -1;
					if (equalsIgnoreCase(value, "skip"))
						aOptions.policy = SoLoud::VOICE_POLICY_SKIP;
					else if (equalsIgnoreCase(value, "oldest"))
						aOptions.policy = SoLoud::VOICE_POLICY_STEAL_OLDEST;
					else if (equalsIgnoreCase(value, "quietest"))
						aOptions.policy = SoLoud::VOICE_POLICY_STEAL_QUIETEST;
					else
					{
						aError = "--policy must be skip, oldest or quietest";
						return -1;
					}
				}
				else if (name == "--format")
				{
					if (!takeValue(value)) return -1;
					if (equalsIgnoreCase(value, "float"))
						aOptions.formatFloat = true;
					else if (equalsIgnoreCase(value, "pcm16") || equalsIgnoreCase(value, "pcm"))
						aOptions.formatFloat = false;
					else
					{
						aError = "--format must be float or pcm16";
						return -1;
					}
				}
				else if (name == "--voices")
				{
					if (!takeValue(value)) return -1;
					if (!parseIntInRange(value, 1, 10000000, aOptions.voices))
					{
						aError = "--voices must be an integer from 1 to 10000000";
						return -1;
					}
				}
				else if (name == "--steal-scan")
				{
					if (!takeValue(value)) return -1;
					if (!parseIntInRange(value, 1, 1000000, aOptions.stealScan))
					{
						aError = "--steal-scan must be an integer from 1 to 1000000";
						return -1;
					}
				}
				else if (name == "--mixer")
				{
					if (!takeValue(value)) return -1;
					if (equalsIgnoreCase(value, "float"))
						aOptions.mixer = SoLoud::MIXER_FLOAT;
					else if (equalsIgnoreCase(value, "int"))
						aOptions.mixer = SoLoud::MIXER_INT;
					else if (equalsIgnoreCase(value, "int32"))
						aOptions.mixer = SoLoud::MIXER_INT32;
					else
					{
						aError = "--mixer must be float, int, or int32";
						return -1;
					}
				}
				else if (name == "--attack" || name == "--decay" || name == "--release")
				{
					if (!takeValue(value)) return -1;
					double seconds = 0.0;
					if (!parseDoubleValue(value, seconds) || seconds < 0.0 || seconds > 60.0)
					{
						aError = name + " must be a number from 0 to 60 seconds";
						return -1;
					}
					if (name == "--attack") aOptions.attack = seconds;
					else if (name == "--decay") aOptions.decay = seconds;
					else aOptions.release = seconds;
				}
				else if (name == "--sustain")
				{
					if (!takeValue(value)) return -1;
					if (!parseDoubleValue(value, aOptions.sustain) || aOptions.sustain < 0.0 || aOptions.sustain > 1.0)
					{
						aError = "--sustain must be a number from 0 to 1";
						return -1;
					}
				}
				else if (name == "--mute-ch")
				{
					if (!takeValue(value)) return -1;
					if (!parseIntList(value, 1, 16, aOptions.muteChannels))
					{
						aError = "--mute-ch needs a list like 2,5,9-10 (channels 1-16)";
						return -1;
					}
				}
				else if (name == "--solo-ch")
				{
					if (!takeValue(value)) return -1;
					if (!parseIntList(value, 1, 16, aOptions.soloChannels))
					{
						aError = "--solo-ch needs a list like 2,5,9-10 (channels 1-16)";
						return -1;
					}
				}
				else if (name == "--mute-track")
				{
					if (!takeValue(value)) return -1;
					if (!parseIntList(value, 1, 9999, aOptions.muteTracks))
					{
						aError = "--mute-track needs a list like 1,3-5 (tracks start at 1)";
						return -1;
					}
				}
				else if (name == "--solo-track")
				{
					if (!takeValue(value)) return -1;
					if (!parseIntList(value, 1, 9999, aOptions.soloTracks))
					{
						aError = "--solo-track needs a list like 1,3-5 (tracks start at 1)";
						return -1;
					}
				}
				else
				{
					aError = "unknown option " + name;
					return -1;
				}
			}
			else if (arg.size() > 1 && arg[0] == '-')
			{
				aError = "unknown option " + arg;
				return -1;
			}
			else
			{
				if (aOptions.input.empty())
					aOptions.input = arg;
				else if (aOptions.output.empty())
					aOptions.output = arg;
				else
				{
					aError = "too many file arguments";
					return -1;
				}
			}
		}

		if (aOptions.input.empty() || aOptions.output.empty())
		{
			aError = "an input MIDI file and an output WAV file are required";
			return -1;
		}
		if (aOptions.input == aOptions.output)
		{
			aError = "the input path and the output path must be different";
			return -1;
		}
		if (aOptions.sf2.empty())
		{
			const char *env = getenv("SOLOUD_SF2");
			if (env && env[0])
				aOptions.sf2 = env;
		}
		if (aOptions.sf2.empty())
		{
			aError = "no SoundFont given; use --sf2 <file.sf2> or set SOLOUD_SF2";
			return -1;
		}
		return 0;
	}

	// ------------------------------------------------------------------
	// Standard MIDI File parser (formats 0 and 1, including RMID wrappers)
	// ------------------------------------------------------------------

	struct MidiEvent
	{
		uint64_t tick;
		uint64_t seq;
		int track;			// 1-based source track
		unsigned char status;	// channel message, note-on with velocity 0 is stored as 0x80
		unsigned char d1;
		unsigned char d2;
	};

	struct TempoEvent
	{
		uint64_t tick;
		uint64_t seq;
		double usPerQuarter;
	};

	struct MidiFile
	{
		MidiFile() : format(0), trackCount(0), ppq(0), smpte(false), smpteTicksPerSecond(0.0) {}

		int format;
		int trackCount;
		int ppq;
		bool smpte;
		double smpteTicksPerSecond;
		std::vector<MidiEvent> events;
		std::vector<TempoEvent> tempos;
	};

	struct TempoSegment
	{
		uint64_t tick;
		double timeAtTick;
		double secondsPerTick;
	};

	unsigned int readU16BE(const unsigned char *aData)
	{
		return ((unsigned int)aData[0] << 8) | (unsigned int)aData[1];
	}

	unsigned int readU32BE(const unsigned char *aData)
	{
		return ((unsigned int)aData[0] << 24) | ((unsigned int)aData[1] << 16) |
			((unsigned int)aData[2] << 8) | (unsigned int)aData[3];
	}

	bool readFile(const std::string &aPath, std::vector<unsigned char> &aData, std::string &aError)
	{
		FILE *file = fopen(aPath.c_str(), "rb");
		if (!file)
		{
			aError = "cannot open '" + aPath + "'";
			return false;
		}
		if (fseek(file, 0, SEEK_END) != 0)
		{
			fclose(file);
			aError = "cannot read '" + aPath + "'";
			return false;
		}
		long size = ftell(file);
		if (size < 0)
		{
			fclose(file);
			aError = "cannot read '" + aPath + "'";
			return false;
		}
		rewind(file);
		aData.resize((size_t)size);
		if (size > 0 && fread(&aData[0], 1, (size_t)size, file) != (size_t)size)
		{
			fclose(file);
			aError = "cannot read '" + aPath + "'";
			return false;
		}
		fclose(file);
		return true;
	}

	bool readVlq(const std::vector<unsigned char> &aData, size_t &aPos, size_t aEnd, uint32_t &aOut)
	{
		uint32_t value = 0;
		for (int i = 0; i < 4; i++)
		{
			if (aPos >= aEnd)
				return false;
			unsigned char byte = aData[aPos++];
			value = (value << 7) | (uint32_t)(byte & 0x7F);
			if ((byte & 0x80) == 0)
			{
				aOut = value;
				return true;
			}
		}
		return false; // a VLQ in a MIDI file is at most four bytes
	}

	bool parseTrack(const std::vector<unsigned char> &aData, size_t aStart, size_t aLength, int aTrackNumber,
		uint64_t &aSeq, MidiFile &aMidi, std::string &aError)
	{
		size_t pos = aStart;
		size_t end = aStart + aLength;
		uint64_t tick = 0;
		unsigned char running = 0;

		while (pos < end)
		{
			uint32_t delta = 0;
			if (!readVlq(aData, pos, end, delta))
			{
				aError = "bad delta time in track " + std::to_string(aTrackNumber);
				return false;
			}
			if (tick > 0xFFFFFFFFFFFFFFFFULL - (uint64_t)delta)
			{
				aError = "tick count overflow in track " + std::to_string(aTrackNumber);
				return false;
			}
			tick += (uint64_t)delta;

			if (pos >= end)
			{
				aError = "event is missing after delta time in track " + std::to_string(aTrackNumber);
				return false;
			}

			unsigned char byte = aData[pos++];
			unsigned char status = 0;
			bool havePendingData = false;
			unsigned char pendingData = 0;

			if (byte & 0x80)
			{
				status = byte;
				if (status < 0xF0)
					running = status;
				else if (status == 0xFF || status == 0xF0 || status == 0xF7)
					running = 0;
			}
			else
			{
				if (running == 0)
				{
					aError = "data byte without a status byte in track " + std::to_string(aTrackNumber);
					return false;
				}
				status = running;
				havePendingData = true;
				pendingData = byte;
			}

			if (status == 0xFF)
			{
				// Meta event.
				if (pos >= end)
				{
					aError = "short meta event in track " + std::to_string(aTrackNumber);
					return false;
				}
				unsigned char type = aData[pos++];
				uint32_t length = 0;
				if (!readVlq(aData, pos, end, length) || length > end - pos)
				{
					aError = "bad meta event length in track " + std::to_string(aTrackNumber);
					return false;
				}

				if (type == 0x2F) // end of track
					break;

				if (type == 0x51 && length == 3)
				{
					unsigned int micros = ((unsigned int)aData[pos] << 16) |
						((unsigned int)aData[pos + 1] << 8) | (unsigned int)aData[pos + 2];
					if (micros > 0)
					{
						TempoEvent tempo;
						tempo.tick = tick;
						tempo.seq = aSeq++;
						tempo.usPerQuarter = (double)micros;
						aMidi.tempos.push_back(tempo);
					}
				}
				pos += length;
				continue;
			}

			if (status == 0xF0 || status == 0xF7)
			{
				// System exclusive event: skip it.
				uint32_t length = 0;
				if (!readVlq(aData, pos, end, length) || length > end - pos)
				{
					aError = "bad SysEx event length in track " + std::to_string(aTrackNumber);
					return false;
				}
				pos += length;
				continue;
			}

			if (status >= 0xF0)
			{
				aError = "unsupported system message in track " + std::to_string(aTrackNumber);
				return false;
			}

			// Channel message.
			unsigned char command = status & 0xF0;
			int dataBytes = (command == 0xC0 || command == 0xD0) ? 1 : 2;
			unsigned char data[2] = { 0, 0 };
			int got = 0;
			if (havePendingData)
			{
				data[0] = pendingData;
				got = 1;
			}
			for (; got < dataBytes; got++)
			{
				if (pos >= end)
				{
					aError = "short channel message in track " + std::to_string(aTrackNumber);
					return false;
				}
				unsigned char dataByte = aData[pos++];
				if (dataByte & 0x80)
				{
					aError = "invalid data byte in track " + std::to_string(aTrackNumber);
					return false;
				}
				data[got] = dataByte;
			}

			// Polyphonic and channel aftertouch are not modelled by MidiSynth.
			if (command == 0xA0 || command == 0xD0)
				continue;

			if (command == 0x90 && data[1] == 0)
				status = (unsigned char)0x80; // note-on with zero velocity is note-off

			MidiEvent event;
			event.tick = tick;
			event.seq = aSeq++;
			event.track = aTrackNumber;
			event.status = status;
			event.d1 = data[0];
			event.d2 = data[1];
			aMidi.events.push_back(event);
		}

		return true;
	}

	bool midiEventLess(const MidiEvent &aA, const MidiEvent &aB)
	{
		if (aA.tick != aB.tick)
			return aA.tick < aB.tick;

		// Note-offs first, then controller/program changes, then note-ons.
		// This keeps repeated notes and channel setup clean at equal ticks.
		int phaseA = ((aA.status & 0xF0) == 0x90) ? 1 : 0;
		int phaseB = ((aB.status & 0xF0) == 0x90) ? 1 : 0;
		if (phaseA != phaseB)
			return phaseA < phaseB;
		if (aA.track != aB.track)
			return aA.track < aB.track;
		return aA.seq < aB.seq;
	}

	bool tempoEventLess(const TempoEvent &aA, const TempoEvent &aB)
	{
		if (aA.tick != aB.tick)
			return aA.tick < aB.tick;
		return aA.seq < aB.seq;
	}

	bool parseMidi(const std::string &aPath, MidiFile &aMidi, std::string &aError)
	{
		std::vector<unsigned char> data;
		if (!readFile(aPath, data, aError))
			return false;

		// Standard MIDI Files start with MThd. RMID (RIFF) files wrap the same
		// data in a RIFF chunk, so look for the first valid MThd header.
		size_t header = std::string::npos;
		for (size_t i = 0; i + 14 <= data.size(); i++)
		{
			if (memcmp(&data[i], "MThd", 4) == 0 && readU32BE(&data[i + 4]) == 6)
			{
				header = i;
				break;
			}
		}
		if (header == std::string::npos)
		{
			aError = "'" + aPath + "' is not a Standard MIDI File (no MThd header)";
			return false;
		}

		aMidi.format = (int)readU16BE(&data[header + 8]);
		aMidi.trackCount = (int)readU16BE(&data[header + 10]);
		unsigned int division = readU16BE(&data[header + 12]);

		if (aMidi.format != 0 && aMidi.format != 1)
		{
			aError = "MIDI format " + std::to_string(aMidi.format) + " is not supported (only formats 0 and 1)";
			return false;
		}
		if (aMidi.trackCount <= 0)
		{
			aError = "MIDI file has no tracks";
			return false;
		}
		if (aMidi.format == 0 && aMidi.trackCount != 1)
		{
			aError = "MIDI format 0 must contain exactly one track";
			return false;
		}

		if (division & 0x8000)
		{
			int smpte = (int)(signed char)((division >> 8) & 0xFF);
			int ticksPerFrame = (int)(division & 0xFF);
			if (smpte >= 0 || ticksPerFrame == 0)
			{
				aError = "invalid SMPTE time division in MIDI header";
				return false;
			}
			double framesPerSecond = (double)(-smpte);
			if (-smpte == 29)
				framesPerSecond = 29.97; // -29 means 30 fps drop frame
			aMidi.smpte = true;
			aMidi.smpteTicksPerSecond = framesPerSecond * ticksPerFrame;
		}
		else
		{
			aMidi.ppq = (int)division;
			if (aMidi.ppq <= 0)
			{
				aError = "MIDI header has zero ticks per quarter note";
				return false;
			}
		}

		uint64_t seq = 0;
		int tracksRead = 0;
		size_t pos = header + 8 + readU32BE(&data[header + 4]);
		while (tracksRead < aMidi.trackCount)
		{
			while (pos + 8 <= data.size() && memcmp(&data[pos], "MTrk", 4) != 0)
			{
				unsigned int chunkLength = readU32BE(&data[pos + 4]);
				if ((size_t)chunkLength > data.size() - (pos + 8))
				{
					aError = "truncated chunk in '" + aPath + "'";
					return false;
				}
				pos += 8 + (size_t)chunkLength;
			}
			if (pos + 8 > data.size())
			{
				aError = "MIDI file declares " + std::to_string(aMidi.trackCount) + " tracks but only " +
					std::to_string(tracksRead) + " are present";
				return false;
			}

			unsigned int length = readU32BE(&data[pos + 4]);
			if ((size_t)length > data.size() - (pos + 8))
			{
				aError = "truncated MIDI track " + std::to_string(tracksRead + 1);
				return false;
			}
			if (!parseTrack(data, pos + 8, (size_t)length, tracksRead + 1, seq, aMidi, aError))
				return false;
			tracksRead++;
			pos += 8 + (size_t)length;
		}

		std::sort(aMidi.events.begin(), aMidi.events.end(), midiEventLess);
		std::sort(aMidi.tempos.begin(), aMidi.tempos.end(), tempoEventLess);
		return true;
	}

	// ------------------------------------------------------------------
	// Tempo map
	// ------------------------------------------------------------------

	bool buildTempoMap(const MidiFile &aMidi, const Options &aOptions, std::vector<TempoSegment> &aSegments, std::string &aError)
	{
		aSegments.clear();

		if (aMidi.smpte)
		{
			if (aOptions.bpm > 0.0)
			{
				aError = "--bpm cannot be used with SMPTE time division; use --tempo instead";
				return false;
			}
			TempoSegment segment;
			segment.tick = 0;
			segment.timeAtTick = 0.0;
			segment.secondsPerTick = 1.0 / aMidi.smpteTicksPerSecond;
			aSegments.push_back(segment);
			return true;
		}

		if (aOptions.bpm > 0.0)
		{
			TempoSegment segment;
			segment.tick = 0;
			segment.timeAtTick = 0.0;
			segment.secondsPerTick = 60.0 / (aOptions.bpm * (double)aMidi.ppq);
			aSegments.push_back(segment);
			return true;
		}

		// Start at 120 BPM, then follow every tempo change in tick order.
		uint64_t previousTick = 0;
		double previousTime = 0.0;
		double secondsPerTick = 500000.0 / 1000000.0 / (double)aMidi.ppq;

		TempoSegment initial;
		initial.tick = 0;
		initial.timeAtTick = 0.0;
		initial.secondsPerTick = secondsPerTick;
		aSegments.push_back(initial);

		for (size_t i = 0; i < aMidi.tempos.size(); i++)
		{
			uint64_t tick = aMidi.tempos[i].tick;
			previousTime += (double)(tick - previousTick) * secondsPerTick;
			previousTick = tick;
			secondsPerTick = aMidi.tempos[i].usPerQuarter / 1000000.0 / (double)aMidi.ppq;

			TempoSegment segment;
			segment.tick = tick;
			segment.timeAtTick = previousTime;
			segment.secondsPerTick = secondsPerTick;
			aSegments.push_back(segment);
		}
		return true;
	}

	double timeForTick(const std::vector<TempoSegment> &aSegments, uint64_t aTick)
	{
		// Find the last segment that starts at or before aTick.
		size_t lo = 0;
		size_t hi = aSegments.size();
		while (lo < hi)
		{
			size_t mid = lo + (hi - lo) / 2;
			if (aSegments[mid].tick <= aTick)
				lo = mid + 1;
			else
				hi = mid;
		}
		const TempoSegment &segment = aSegments[lo - 1];
		return segment.timeAtTick + (double)(aTick - segment.tick) * segment.secondsPerTick;
	}

	// ------------------------------------------------------------------
	// WAV writer (16-bit PCM or 32-bit IEEE float, mono or stereo)
	// ------------------------------------------------------------------

	void putU16LE(unsigned char *aData, unsigned int aValue)
	{
		aData[0] = (unsigned char)(aValue & 0xFF);
		aData[1] = (unsigned char)((aValue >> 8) & 0xFF);
	}

	void putU32LE(unsigned char *aData, uint32_t aValue)
	{
		aData[0] = (unsigned char)(aValue & 0xFF);
		aData[1] = (unsigned char)((aValue >> 8) & 0xFF);
		aData[2] = (unsigned char)((aValue >> 16) & 0xFF);
		aData[3] = (unsigned char)((aValue >> 24) & 0xFF);
	}

	short toS16(float aValue)
	{
		if (aValue > 1.0f) aValue = 1.0f;
		if (aValue < -1.0f) aValue = -1.0f;
		return (short)(aValue * 32767.0f + (aValue >= 0.0f ? 0.5f : -0.5f));
	}

	class WavWriter
	{
	public:
		WavWriter() : mFile(0), mChannels(0), mSampleRate(0), mDataBytes(0), mFloat(false) {}

		~WavWriter()
		{
			if (mFile)
				fclose(mFile);
		}

		bool create(const std::string &aPath, unsigned int aRate, unsigned int aChannels, bool aFloat, uint64_t aExpectedDataBytes, std::string &aError)
		{
			mFile = fopen(aPath.c_str(), "wb");
			if (!mFile)
			{
				aError = "cannot create '" + aPath + "'";
				return false;
			}
			mSampleRate = aRate;
			mChannels = aChannels;
			mDataBytes = 0;
			mFloat = aFloat;

			// Write the final sizes up front so a player can open the file
			// while it is still being rendered. Data is flushed periodically.
			unsigned char header[56];
			size_t headerSize = 0;
			buildHeader(header, headerSize, aExpectedDataBytes);
			if (fwrite(header, 1, headerSize, mFile) != headerSize || fflush(mFile) != 0)
			{
				fclose(mFile);
				mFile = 0;
				remove(aPath.c_str());
				aError = "failed to write WAV header";
				return false;
			}
			return true;
		}

		bool flush(std::string &aError)
		{
			if (!mFile)
				return true;
			if (fflush(mFile) != 0)
			{
				aError = "failed to flush WAV data";
				return false;
			}
			return true;
		}

		// aStereoSamples holds interleaved stereo float samples. Up to
		// RENDER_BLOCK frames can be passed at once.
		bool writeStereoSamples(const float *aStereoSamples, unsigned int aFrames, double &aPeak, std::string &aError)
		{
			if (mFloat)
			{
				// 32-bit IEEE float: write the samples as they are, without
				// clipping or 16-bit quantization.
				float samples[RENDER_BLOCK * 2];
				for (unsigned int i = 0; i < aFrames; i++)
				{
					float left = aStereoSamples[i * 2];
					float right = aStereoSamples[i * 2 + 1];
					if (mChannels == 1)
					{
						float mono = (left + right) * 0.5f;
						double level = fabs((double)mono);
						if (level > aPeak) aPeak = level;
						samples[i] = mono;
					}
					else
					{
						double levelL = fabs((double)left);
						double levelR = fabs((double)right);
						if (levelL > aPeak) aPeak = levelL;
						if (levelR > aPeak) aPeak = levelR;
						samples[i * 2] = left;
						samples[i * 2 + 1] = right;
					}
				}

				size_t count = (size_t)aFrames * mChannels;
				if (fwrite(samples, sizeof(float), count, mFile) != count)
				{
					aError = "failed to write WAV data (disk full?)";
					return false;
				}
				mDataBytes += (uint64_t)count * 4;
				return true;
			}

			short samples[RENDER_BLOCK * 2];
			for (unsigned int i = 0; i < aFrames; i++)
			{
				float left = aStereoSamples[i * 2];
				float right = aStereoSamples[i * 2 + 1];
				if (mChannels == 1)
				{
					float mono = (left + right) * 0.5f;
					double level = fabs((double)mono);
					if (level > aPeak) aPeak = level;
					samples[i] = toS16(mono);
				}
				else
				{
					double levelL = fabs((double)left);
					double levelR = fabs((double)right);
					if (levelL > aPeak) aPeak = levelL;
					if (levelR > aPeak) aPeak = levelR;
					samples[i * 2] = toS16(left);
					samples[i * 2 + 1] = toS16(right);
				}
			}

			size_t count = (size_t)aFrames * mChannels;
			if (fwrite(samples, sizeof(short), count, mFile) != count)
			{
				aError = "failed to write WAV data (disk full?)";
				return false;
			}
			mDataBytes += (uint64_t)count * 2;
			return true;
		}

		bool finish(std::string &aError)
		{
			if (!mFile)
			{
				aError = "WAV file is not open";
				return false;
			}
			// RIFF size and data size are 32-bit fields.
			if (mDataBytes > 0xFFFFFFFFULL - (mFloat ? 48ULL : 36ULL))
			{
				aError = "WAV data is too large";
				return false;
			}

			unsigned char header[56];
			size_t headerSize = 0;
			buildHeader(header, headerSize, mDataBytes);

			bool ok = true;
			if (fseek(mFile, 0, SEEK_SET) != 0 || fwrite(header, 1, headerSize, mFile) != headerSize)
				ok = false;
			if (fclose(mFile) != 0)
				ok = false;
			mFile = 0;
			if (!ok)
				aError = "failed to finish WAV file";
			return ok;
		}

		void abort()
		{
			if (mFile)
			{
				fclose(mFile);
				mFile = 0;
			}
		}

	private:
		// Writes either a 44-byte PCM header or a 56-byte float header with a
		// fact chunk.
		void buildHeader(unsigned char *aHeader, size_t &aSize, uint64_t aDataBytes)
		{
			memset(aHeader, 0, 56);
			unsigned int bytesPerSample = mFloat ? 4 : 2;
			unsigned int blockAlign = mChannels * bytesPerSample;
			size_t size = mFloat ? 56 : 44;
			aSize = size;
			memcpy(aHeader, "RIFF", 4);
			putU32LE(aHeader + 4, (uint32_t)((size - 8) + aDataBytes));
			memcpy(aHeader + 8, "WAVEfmt ", 8);
			putU32LE(aHeader + 16, 16);
			putU16LE(aHeader + 20, mFloat ? 3 : 1); // 3 = IEEE float, 1 = PCM
			putU16LE(aHeader + 22, mChannels);
			putU32LE(aHeader + 24, mSampleRate);
			putU32LE(aHeader + 28, mSampleRate * blockAlign);
			putU16LE(aHeader + 32, blockAlign);
			putU16LE(aHeader + 34, bytesPerSample * 8);
			if (mFloat)
			{
				// Non-PCM WAV files carry a fact chunk with the sample count.
				memcpy(aHeader + 36, "fact", 4);
				putU32LE(aHeader + 40, 4);
				putU32LE(aHeader + 44, (uint32_t)(aDataBytes / blockAlign));
				memcpy(aHeader + 48, "data", 4);
				putU32LE(aHeader + 52, (uint32_t)aDataBytes);
			}
			else
			{
				memcpy(aHeader + 36, "data", 4);
				putU32LE(aHeader + 40, (uint32_t)aDataBytes);
			}
		}

		FILE *mFile;
		unsigned int mChannels;
		unsigned int mSampleRate;
		uint64_t mDataBytes;
		bool mFloat;
	};

	// ------------------------------------------------------------------
	// Render
	// ------------------------------------------------------------------

	bool namedPolicy(int aPolicy, const char *&aName)
	{
		switch (aPolicy)
		{
		case SoLoud::VOICE_POLICY_SKIP: aName = "skip"; return true;
		case SoLoud::VOICE_POLICY_STEAL_OLDEST: aName = "oldest"; return true;
		case SoLoud::VOICE_POLICY_STEAL_QUIETEST: aName = "quietest"; return true;
		default: aName = "unknown"; return false;
		}
	}

	int renderMidi(const Options &aOptions, const MidiFile &aMidi)
	{
		std::string error;

		for (size_t i = 0; i < aOptions.muteTracks.size(); i++)
		{
			if (aOptions.muteTracks[i] > aMidi.trackCount)
			{
				fprintf(stderr, "Error: --mute-track %d is out of range; the MIDI file has %d track(s).\n",
					aOptions.muteTracks[i], aMidi.trackCount);
				return 1;
			}
		}
		for (size_t i = 0; i < aOptions.soloTracks.size(); i++)
		{
			if (aOptions.soloTracks[i] > aMidi.trackCount)
			{
				fprintf(stderr, "Error: --solo-track %d is out of range; the MIDI file has %d track(s).\n",
					aOptions.soloTracks[i], aMidi.trackCount);
				return 1;
			}
		}

		std::vector<TempoSegment> tempoMap;
		if (!buildTempoMap(aMidi, aOptions, tempoMap, error))
		{
			fprintf(stderr, "Error: %s\n", error.c_str());
			return 1;
		}

		// Load the SoundFont before printing the summary so the preset count
		// can be shown and a bad font fails early.
		SoLoud::SoundFont soundFont;
		SoLoud::result result = soundFont.load(aOptions.sf2.c_str());
		if (result != SoLoud::SO_NO_ERROR || !soundFont.loaded())
		{
			fprintf(stderr, "Error: cannot load SoundFont '%s' (SoLoud result %u).\n", aOptions.sf2.c_str(), result);
			return 1;
		}

		size_t noteCount = 0;
		bool channelUsed[16] = { false };
		for (size_t i = 0; i < aMidi.events.size(); i++)
		{
			const MidiEvent &event = aMidi.events[i];
			if (event.status == 0x90)
				noteCount++;
			channelUsed[event.status & 0x0F] = true;
		}

		const char *policyName = "unknown";
		namedPolicy(aOptions.policy, policyName);

		printf("MIDI: %s\n", aOptions.input.c_str());
		if (aMidi.smpte)
			printf("  Format %d, %d track(s), SMPTE timing at %.3f ticks/second\n",
				aMidi.format, aMidi.trackCount, aMidi.smpteTicksPerSecond);
		else
			printf("  Format %d, %d track(s), %d ticks per quarter note\n",
				aMidi.format, aMidi.trackCount, aMidi.ppq);
		printf("  %llu note(s), %llu channel event(s)\n",
			(unsigned long long)noteCount, (unsigned long long)aMidi.events.size());

		if (aMidi.smpte)
		{
			if (aOptions.tempo != 1.0)
				printf("  Tempo: SMPTE timing, speed x%.3f\n", aOptions.tempo);
		}
		else if (aOptions.bpm > 0.0)
		{
			printf("  Tempo: %.2f BPM (override", aOptions.bpm);
			if (aOptions.tempo != 1.0)
				printf(", speed x%.3f", aOptions.tempo);
			printf(")\n");
		}
		else
		{
			double startMicros = 500000.0;
			if (!aMidi.tempos.empty() && aMidi.tempos[0].tick == 0)
				startMicros = aMidi.tempos[0].usPerQuarter;
			printf("  Tempo: MIDI tempo map, starts at %.2f BPM", 60000000.0 / startMicros);
			if (aMidi.tempos.size() > 1)
				printf(" (%llu changes)", (unsigned long long)aMidi.tempos.size());
			if (aOptions.tempo != 1.0)
				printf(", speed x%.3f", aOptions.tempo);
			printf("\n");
		}

		printf("  Channels with events:");
		for (int c = 0; c < 16; c++)
		{
			if (channelUsed[c])
				printf(" %d", c + 1);
		}
		printf("\n");
		printf("SoundFont: %s (presets: %u, zones: %d)\n", aOptions.sf2.c_str(),
			soundFont.getPresetCount(), soundFont.getZoneCount());

		// Work out which channel events are audible and when they happen.
		auto channelAllowed = [&](int aChannel) -> bool
		{
			if (!aOptions.soloChannels.empty() && !containsValue(aOptions.soloChannels, aChannel + 1))
				return false;
			if (containsValue(aOptions.muteChannels, aChannel + 1))
				return false;
			if (aOptions.noDrums && aChannel == 9)
				return false;
			return true;
		};
		auto trackAllowed = [&](int aTrack) -> bool
		{
			if (!aOptions.soloTracks.empty() && !containsValue(aOptions.soloTracks, aTrack))
				return false;
			if (containsValue(aOptions.muteTracks, aTrack))
				return false;
			return true;
		};

		uint64_t maxFrames = 0;
		if (aOptions.maxSeconds > 0.0)
			maxFrames = (uint64_t)(aOptions.maxSeconds * (double)aOptions.rate + 0.5);

		struct ScheduledEvent
		{
			uint64_t frame;
			MidiEvent event;
		};
		std::vector<ScheduledEvent> scheduled;
		scheduled.reserve(aMidi.events.size());

		uint64_t lastFrame = 0;
		size_t skippedNotes = 0;
		for (size_t i = 0; i < aMidi.events.size(); i++)
		{
			const MidiEvent &source = aMidi.events[i];
			int channel = source.status & 0x0F;
			if (!trackAllowed(source.track) || !channelAllowed(channel))
				continue;

			MidiEvent event = source;
			unsigned char command = event.status & 0xF0;
			if (aOptions.transpose != 0 && channel != 9 && (command == 0x80 || command == 0x90))
			{
				int note = (int)event.d1 + aOptions.transpose;
				if (note < 0 || note > 127)
				{
					if (command == 0x90)
						skippedNotes++;
					continue;
				}
				event.d1 = (unsigned char)note;
			}

			double seconds = timeForTick(tempoMap, event.tick) / aOptions.tempo;
			double framePosition = seconds * (double)aOptions.rate;
			if (maxFrames > 0 && framePosition >= (double)maxFrames)
				continue;
			if (framePosition > 9.0e18)
			{
				fprintf(stderr, "Error: an event is too far into the MIDI file to render; use --max-seconds to cut the song first.\n");
				return 1;
			}

			uint64_t frame = (uint64_t)(framePosition + 0.5);
			if (maxFrames > 0 && frame >= maxFrames)
				continue;

			ScheduledEvent item;
			item.frame = frame;
			item.event = event;
			scheduled.push_back(item);
			if (frame > lastFrame)
				lastFrame = frame;
		}

		if (scheduled.empty())
		{
			fprintf(stderr, "Error: no audible events to render. Check the mute/solo options and --max-seconds.\n");
			return 1;
		}

		uint64_t tailFrames = (uint64_t)(aOptions.tail * (double)aOptions.rate + 0.5);
		if (lastFrame > 0xFFFFFFFFFFFFFFFFULL - tailFrames)
		{
			fprintf(stderr, "Error: render length is too large.\n");
			return 1;
		}
		uint64_t totalFrames = lastFrame + tailFrames;
		if (maxFrames > 0 && totalFrames > maxFrames)
			totalFrames = maxFrames;
		// With --tail 0 the last event lands exactly on the end; keep one
		// sample so that the last event can still sound.
		if (totalFrames <= lastFrame)
			totalFrames = lastFrame + 1;

		uint64_t bytesPerFrame = (uint64_t)aOptions.channels * (aOptions.formatFloat ? 4ULL : 2ULL);
		uint64_t maxDataBytes = 0xFFFFFFFFULL - (aOptions.formatFloat ? 48ULL : 36ULL);
		if (totalFrames > maxDataBytes / bytesPerFrame)
		{
			fprintf(stderr, "Error: %.2f seconds of %d-channel output does not fit in a WAV file (4 GB limit).\n",
				(double)totalFrames / (double)aOptions.rate, aOptions.channels);
			fprintf(stderr, "Use --max-seconds to render a shorter part.\n");
			return 1;
		}

		// Set up SoLoud on the null driver and render by hand.
		SoLoud::FreeverbFilter reverbFilter;
		SoLoud::Soloud soloud;
		SoLoud::MidiSynth synth;

		// Float output skips all clipping so peaks can go above 1.0; PCM16
		// uses the plain hard clip of the mixer and the 16-bit conversion.
		unsigned int flags = aOptions.formatFloat ? SoLoud::Soloud::NO_CLIPPING : 0;
		result = soloud.init(flags, SoLoud::Soloud::NULLDRIVER, (unsigned int)aOptions.rate, 1024, 2);
		if (result != SoLoud::SO_NO_ERROR)
		{
			fprintf(stderr, "Error: cannot initialize SoLoud (result %u).\n", result);
			return 1;
		}

		bool failed = false;
		bool outputCreated = false;
		WavWriter writer;
		double peak = 0.0;
		uint64_t renderedFrames = 0;
		clock_t renderStart = 0;

		result = synth.setSoundFont(&soundFont);
		if (result != SoLoud::SO_NO_ERROR)
		{
			fprintf(stderr, "Error: cannot attach the SoundFont to the synth (result %u).\n", result);
			failed = true;
		}

		if (!failed)
		{
			soloud.setPostClipScaler(1.0f);

			// Freeverb's WET parameter scales its output as wet = 3*w and
			// dry = 2*(1-w). Use a small WET value for small room amounts and
			// fold the dry gain back into the master volume, so --reverb only
			// adds the room sound and keeps the dry level unchanged.
			float masterGain = (float)aOptions.gain;
			if (aOptions.reverb > 0.0)
			{
				float wetParam = (float)(aOptions.reverb * 0.25);
				masterGain /= 2.0f * (1.0f - wetParam);

				reverbFilter.setParams(0.0f, 0.75f, 0.4f, 1.0f);
				soloud.setGlobalFilter(0, &reverbFilter);
				soloud.setFilterParameter(0, 0, SoLoud::FreeverbFilter::WET, wetParam);
				soloud.setFilterParameter(0, 0, SoLoud::FreeverbFilter::ROOMSIZE, 0.75f);
				soloud.setFilterParameter(0, 0, SoLoud::FreeverbFilter::DAMP, 0.4f);
				soloud.setFilterParameter(0, 0, SoLoud::FreeverbFilter::WIDTH, 1.0f);
				soloud.setFilterParameter(0, 0, SoLoud::FreeverbFilter::FREEZE, 0.0f);
			}
			soloud.setGlobalVolume(masterGain);

			synth.setSamplerate((float)aOptions.rate);
			synth.setVoicePolicy(aOptions.policy);
			if (aOptions.voices > 0)
				synth.setVoiceLimit(aOptions.voices);
			synth.setStealScanLimit(aOptions.stealScan);
			synth.setMixer(aOptions.mixer);
			// Negative values keep the SoundFont envelope for that stage.
			synth.setEnvelopeOverrides(
				aOptions.attack >= 0.0 ? (float)aOptions.attack : -1.0f,
				aOptions.decay >= 0.0 ? (float)aOptions.decay : -1.0f,
				aOptions.sustain >= 0.0 ? (float)aOptions.sustain : -1.0f,
				aOptions.release >= 0.0 ? (float)aOptions.release : -1.0f);
			soloud.play(synth, 1.0f, 0.0f, false);

			if (!writer.create(aOptions.output, (unsigned int)aOptions.rate, (unsigned int)aOptions.channels, aOptions.formatFloat, totalFrames * bytesPerFrame, error))
			{
				fprintf(stderr, "Error: %s\n", error.c_str());
				failed = true;
			}
			else
			{
				outputCreated = true;
			}
		}

		if (!failed)
		{
			printf("Output: %s (%d Hz, %s, %s, policy %s, voices %d)\n",
				aOptions.output.c_str(), aOptions.rate, aOptions.channels == 1 ? "mono" : "stereo",
				aOptions.formatFloat ? "32-bit float" : "16-bit PCM",
				policyName,
				aOptions.voices > 0 ? aOptions.voices : SoLoud::MidiSynthInstance::DEFAULT_VOICE_LIMIT);
			if (aOptions.gain != 1.0)
				printf("  Gain: x%.3f\n", aOptions.gain);
			if (aOptions.policy == SoLoud::VOICE_POLICY_STEAL_OLDEST)
				printf("  Steal scan limit: %d\n", aOptions.stealScan);
			if (aOptions.attack >= 0.0 || aOptions.decay >= 0.0 || aOptions.sustain >= 0.0 || aOptions.release >= 0.0)
			{
				printf("  ADSR override:");
				if (aOptions.attack >= 0.0) printf(" attack %.3f s", aOptions.attack);
				if (aOptions.decay >= 0.0) printf(" decay %.3f s", aOptions.decay);
				if (aOptions.sustain >= 0.0) printf(" sustain %.3f", aOptions.sustain);
				if (aOptions.release >= 0.0) printf(" release %.3f s", aOptions.release);
				printf("\n");
			}
			if (aOptions.reverb > 0.0)
				printf("  Reverb: %.3f\n", aOptions.reverb);
			if (aOptions.transpose != 0)
				printf("  Transpose: %+d semitone(s) on pitched channels\n", aOptions.transpose);
			if (aOptions.noDrums)
				printf("  Drums (channel 10): muted\n");
			if (!aOptions.muteChannels.empty() || !aOptions.soloChannels.empty() ||
				!aOptions.muteTracks.empty() || !aOptions.soloTracks.empty())
				printf("  Channel/track filters active: %llu event(s) will sound\n",
					(unsigned long long)scheduled.size());
			if (skippedNotes > 0)
				printf("  %llu note(s) skipped because transpose moved them outside MIDI range\n",
					(unsigned long long)skippedNotes);
			printf("Rendering %llu frames (%.3f s)...\n", (unsigned long long)totalFrames,
				(double)totalFrames / (double)aOptions.rate);
			fflush(stdout);

			renderStart = clock();
			auto renderWallStart = std::chrono::steady_clock::now();
			double lastProgress = 0.0;
			float mixBuffer[RENDER_BLOCK * 2];
			size_t nextEvent = 0;
			uint64_t framePosition = 0;

			while (framePosition < totalFrames)
			{
				// Send every event that falls inside this block, then mix it.
				while (nextEvent < scheduled.size() && scheduled[nextEvent].frame < framePosition + RENDER_BLOCK)
				{
					const MidiEvent &event = scheduled[nextEvent].event;
					uint32_t message = (uint32_t)event.status |
						((uint32_t)event.d1 << 8) | ((uint32_t)event.d2 << 16);
					synth.sendMessage(message);
					nextEvent++;
				}

				unsigned int chunk = (unsigned int)std::min<uint64_t>(RENDER_BLOCK, totalFrames - framePosition);
				soloud.mix(mixBuffer, chunk);
				if (!writer.writeStereoSamples(mixBuffer, chunk, peak, error))
				{
					fprintf(stderr, "Error: %s\n", error.c_str());
					failed = true;
					break;
				}
				framePosition += chunk;

				auto now = std::chrono::steady_clock::now();
				double elapsed = std::chrono::duration<double>(now - renderWallStart).count();
				if (elapsed - lastProgress >= 1.0 || framePosition >= totalFrames)
				{
					double pct = totalFrames > 0 ? 100.0 * (double)framePosition / (double)totalFrames : 100.0;
					double eta = framePosition > 0 ? elapsed * (double)(totalFrames - framePosition) / (double)framePosition : 0.0;
					printf("Progress: %.1f%% (%llu/%llu frames), elapsed %.1f s, ETA %.1f s\n",
						pct, (unsigned long long)framePosition, (unsigned long long)totalFrames, elapsed, eta);
					fflush(stdout);
					lastProgress = elapsed;
					if (!writer.flush(error))
					{
						fprintf(stderr, "Error: %s\n", error.c_str());
						failed = true;
						break;
					}
				}
			}

			renderedFrames = framePosition;
			double renderSeconds = (double)(clock() - renderStart) / CLOCKS_PER_SEC;

			if (!failed)
			{
				if (!writer.finish(error))
				{
					fprintf(stderr, "Error: %s\n", error.c_str());
					failed = true;
				}
				else
				{
					printf("Wrote %s\n", aOptions.output.c_str());
					printf("  %llu frames, %.3f s, %.2f MB\n", (unsigned long long)renderedFrames,
						(double)renderedFrames / (double)aOptions.rate,
						(double)(renderedFrames * bytesPerFrame + 44ULL) / (1024.0 * 1024.0));
					printf("  Peak level: ");
					if (peak > 0.0)
						printf("%.2f dBFS\n", 20.0 * log10(peak));
					else
						printf("-inf dBFS (silence)\n");
					printf("  Render time: %.2f s (%.2fx real time)\n", renderSeconds,
						renderSeconds > 0.0 ? ((double)renderedFrames / (double)aOptions.rate) / renderSeconds : 0.0);
				}
			}
		}

		if (failed)
			writer.abort();

		// Drop notes, tear down the audio graph, and let the synth forget its
		// instance before the SoundFont and SoLoud objects go away.
		synth.allNotesOff(true);
		soloud.deinit();
		synth.detachInstance();

		if (failed)
		{
			if (outputCreated)
				remove(aOptions.output.c_str());
			return 1;
		}
		return 0;
	}
}

int main(int argc, char *argv[])
{
	Options options;
	std::string error;
	int parsed = parseOptions(argc, argv, options, error);
	if (parsed == 1)
		return 0;
	if (parsed < 0)
	{
		fprintf(stderr, "Error: %s\n\n", error.c_str());
		printUsage(stderr);
		return 2;
	}

	MidiFile midi;
	if (!parseMidi(options.input, midi, error))
	{
		fprintf(stderr, "Error: %s\n", error.c_str());
		return 1;
	}

	return renderMidi(options, midi);
}
