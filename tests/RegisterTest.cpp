// The sequencer's chip writes, register by register, against what Landstalker's own Z80 sound
// driver writes (code/audio/sounddrv.asm in the disassembly; line references are to it). Built from
// the driver's sources with RecordingChips.cpp in place of SoundChips.cpp.
#include "RecordingChips.h"
#include "Sequence.h"
#include "Sequencer.h"

#include <algorithm>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#define CHECK(condition) do { if (!(condition)) { std::cerr << "  " #condition " failed at line " << __LINE__ << '\n'; return false; } } while (false)

namespace
{
	using RegisterTest::Write;
	using RegisterTest::writes;
	using Writes = std::vector<Write>;

	std::string instruments, parameters;

	std::string Read(const std::string& name)
	{
		std::ifstream file(name, std::ios::binary);
		return {std::istreambuf_iterator<char>{file}, {}};
	}

	std::unique_ptr<Cube::Sequencer> Create(const std::vector<std::pair<int, std::string>>& tracks)
	{
		auto seq = std::make_unique<Cube::Sequencer>(48000);
		seq->Load(Cube::ReadInstruments(instruments, parameters));
		for (const auto& [id, yaml] : tracks) seq->Load(uint8_t(id), Cube::ReadTrack(yaml, std::nullopt));
		writes.clear();
		return seq;
	}

	Writes Command(Cube::Sequencer& seq, uint8_t command)
	{
		writes.clear();
		seq.Command(command, 0);
		return std::exchange(writes, {});
	}

	// The writes of the next ticks, one list a tick, rendering a frame at a time (a tick of a
	// channel that plays always writes something)
	std::vector<Writes> Ticks(Cube::Sequencer& seq, std::size_t count)
	{
		std::vector<Writes> ticks;
		int16_t frame[2];
		for (int guard = 0; ticks.size() < count && guard < 48000 * 30; ++guard)
		{
			writes.clear();
			seq.Render(frame, 1);
			if (!writes.empty()) ticks.push_back(writes);
		}
		writes.clear();
		return ticks;
	}

	Write Y(int part, int reg, int value) { return {'Y', part, reg, value}; }

	// The FM frequencies (block and F-number) written to a channel's registers, in order
	std::vector<int> Frequencies(const Writes& list, int part, int channel)
	{
		std::vector<int> out;
		int high = -1;
		for (const auto& w : list)
		{
			if (w.kind != 'Y' || w.part != part) continue;
			if (w.reg == 0xA4 + channel) high = w.value;
			else if (w.reg == 0xA0 + channel && high >= 0) out.push_back(high << 8 | w.value);
		}
		return out;
	}

	// The PSG attenuation bytes written for a tone channel
	std::vector<int> Attenuations(const Writes& list, int channel)
	{
		std::vector<int> out;
		for (const auto& w : list)
		{
			if (w.kind == 'P' && (w.value & 0xF0) == (0x90 | channel << 5)) out.push_back(w.value);
		}
		return out;
	}

	bool Contains(const Writes& list, const Writes& sequence)
	{
		auto at = list.begin();
		for (const auto& w : sequence)
		{
			at = std::find(at, list.end(), w);
			if (at == list.end()) return false;
			++at;
		}
		return true;
	}

	const std::string tone = "    - {cmd: instrument, id: 11}\n    - {cmd: volume, volume: 15}\n";

	// A note with a slide speed set becomes the slide's target: its frequency is written with the
	// key-on, then the slid one (YM1_Parse_PlayNote, :1032-1080). Once the slide reaches its target
	// it is over (YM1_Slide_Reset clears the target, :1157-1163) and the vibrato's steps add up from
	// there (YM1_Vibrato, EndPart, :1165-1215), every tick.
	bool SlideThenVibrato()
	{
		// A4 is 2C46h, A#4 2C87h; table 4 steps -1 -1 0 1 1 1 1 0 -1 -1, no delay
		auto seq = Create({{1, "channels:\n  fm1:\n" + tone + "    - {cmd: vibrato, id: 0x40}\n"
			"    - {note: A4, length: 0}\n    - {cmd: key_off, portamento_speed: 126}\n    - {note: A#4, length: 30}\n"}});
		Command(*seq, 1);
		const auto ticks = Ticks(*seq, 12);
		CHECK(ticks.size() == 12);
		CHECK(Frequencies(ticks[0], 0, 0) == (std::vector{0x2C46, 0x2C87, 0x2C86}));
		CHECK(Contains(ticks[0], {Y(0, 0xA0, 0x87), Y(0, 0x28, 0xF0), Y(0, 0xA4, 0x2C), Y(0, 0xA0, 0x86)}));
		std::vector<int> held;
		for (std::size_t i = 1; i < ticks.size(); ++i) held.push_back(Frequencies(ticks[i], 0, 0).back());
		CHECK(held == (std::vector{0x2C85, 0x2C85, 0x2C86, 0x2C87, 0x2C88, 0x2C89, 0x2C89, 0x2C88, 0x2C87, 0x2C86, 0x2C85}));
		return true;
	}

	// An FM channel writes its frequency every tick until its stream ends, a rest's and the ticks
	// before its first note too (YM1_Parse_ReadDuration and YM2_Parse_ReadDuration loop back to the
	// held-note part, :1081-1095, :1472-1491): a type 2 effect resting on FM4 retunes the channel
	// (to the frequency its slot last had, 0 at first).
	bool RestsWriteTheFrequency()
	{
		auto seq = Create({{0x41, "type: 2\nchannels:\n  fm4:\n    - {rest: true, length: 2}\n" + tone +
			"    - {note: C4, length: 4}\n"}});
		Command(*seq, 0x41);
		const auto ticks = Ticks(*seq, 2);
		CHECK(ticks.size() == 2);
		for (const auto& tick : ticks) CHECK(Frequencies(tick, 1, 0) == std::vector{0});
		return true;
	}

	// FM4 and FM5 write a note's frequency with YM1's register operands, which FM3 left at
	// A6h/A2h: to FM6's registers, the DAC channel's (YM2_Parse_PlayNote, :1442-1470). They key on
	// at their frequency so far and get the note's in the held-note part.
	bool FM4NoteGoesToFM6()
	{
		auto seq = Create({{1, "channels:\n  fm4:\n" + tone + "    - {note: A4, length: 4}\n"}});
		Command(*seq, 1);
		const auto ticks = Ticks(*seq, 1);
		CHECK(ticks.size() == 1);
		CHECK(Contains(ticks[0], {Y(1, 0xA6, 0x2C), Y(1, 0xA2, 0x46), Y(0, 0x28, 0xF4), Y(1, 0xA4, 0x2C), Y(1, 0xA0, 0x46)}));
		CHECK(Frequencies(ticks[0], 1, 0) == std::vector{0x2C46});
		return true;
	}

	// A PSG note neither held nor reaching its key-off point releases on its last tick
	// (PSG_Env_Store, PSG_Release_Key, :2296-2330), so the next note restarts the envelope
	// (Set_New_Note, :2141-2156). Envelope 2 steps 0Fh, 0Eh, 0Eh, 0Dh...
	bool PsgNoteReleasesOnItsLastTick()
	{
		auto seq = Create({{1, "channels:\n  psg1:\n    - {cmd: volume, envelope: 2, volume: 15}\n"
			"    - {cmd: key_off, release: 5}\n    - {note: A4, length: 3}\n    - {note: A4, length: 3}\n"}});
		Command(*seq, 1);
		std::vector<int> levels;
		for (const auto& tick : Ticks(*seq, 6)) levels.push_back(Attenuations(tick, 0).back());
		CHECK(levels == (std::vector{0x90, 0x91, 0x91, 0x90, 0x91, 0x91}));
		return true;
	}

	// A PSG volume command changes the envelope and keeps its step (PSG_LoadInstrument,
	// :2389-2423); a rest carries the note on (PSG_Parse_KeepInstr, :2183-2186). Envelope 4 holds
	// at its third step, 8Eh.
	bool PsgEnvelopeKeepsItsStep()
	{
		auto seq = Create({{1, "channels:\n  psg1:\n    - {cmd: key_off, release: 0, hold: true}\n"
			"    - {cmd: volume, envelope: 2, volume: 15}\n    - {note: A4, length: 2}\n"
			"    - {cmd: volume, envelope: 4, volume: 15}\n    - {rest: true, length: 2}\n"}});
		Command(*seq, 1);
		std::vector<int> levels;
		for (const auto& tick : Ticks(*seq, 4)) levels.push_back(Attenuations(tick, 0).back());
		CHECK(levels == (std::vector{0x90, 0x91, 0x91, 0x91}));
		return true;
	}

	// Nothing resets the chips or stops the driver's clock: like the Z80 driver's, with nothing left
	// to play it ticks on, and an autofade the stopped track set still runs out, fades and ends in
	// StopMusic (UpdateSound, :652-705; StopMusic leaves MUSIC_AUTOFADE_TIMER, :568-644). The DAC's
	// pan stays as the track left it.
	bool StopLeavesTheDriverTicking()
	{
		auto seq = Create({{1, "autofade: 3\nchannels:\n  dac:\n    - {cmd: pan, right: true}\n"
			"    - {rest: true, length: 100}\n"}});
		Command(*seq, 1);
		CHECK(Contains(Ticks(*seq, 1)[0], {Y(1, 0xB6, 0x40)}));
		const auto stop = Command(*seq, CUBE_STOP);
		CHECK(std::none_of(stop.begin(), stop.end(), [](const Write& w) { return w.kind == 'R' || (w.part == 1 && w.reg == 0xB6); }));
		CHECK(!seq->Playing());
		// The fade's twelve steps of 19 ticks end in StopMusic's key-offs
		const auto ticks = Ticks(*seq, 1);
		CHECK(ticks.size() == 1 && Contains(ticks[0], {Y(0, 0x28, 0), Y(0, 0x28, 1), Y(0, 0x28, 2), Y(0, 0x28, 4), Y(0, 0x28, 5)}));
		CHECK(std::none_of(ticks[0].begin(), ticks[0].end(), [](const Write& w) { return w.kind == 'R' || (w.part == 1 && w.reg == 0xB6); }));
		return true;
	}

	// The boot command (init, :1-17) runs StopMusic, which leaves FM1-FM5 at volume 0 (:568-589),
	// and Load_Music centres FM4 and FM5 (:449-451). A type 2 effect ending on FM5 gives the music's
	// instrument back at the music's volume (:1330-1345): before any volume command, that 0.
	bool BootLeavesVolumeZero()
	{
		const std::string effect = "type: 2\nchannels:\n  fm5:\n" + tone + "    - {note: C4, length: 3}\n";
		const auto run = [&](const std::string& volume)
		{
			auto seq = Create({{0x41, effect}, {1, "channels:\n  fm5:\n    - {cmd: instrument, id: 11}\n" + volume +
				"    - {rest: true, length: 50}\n"}});
			Command(*seq, 0x41);
			Command(*seq, 1);
			return Ticks(*seq, 6);
		};
		const auto implicit = run(""), spelled = run("    - {cmd: volume, volume: 0}\n");
		CHECK(implicit.size() == 6 && implicit == spelled);
		Writes all;
		for (const auto& tick : implicit) all.insert(all.end(), tick.begin(), tick.end());
		CHECK(Contains(all, {Y(1, 0xB5, 0xC0)}));
		return true;
	}

	// The frames, rendered one at a time, on which the sequencer writes something other than DAC
	// data (its ticks, while a channel plays), and the DAC data writes on the way
	std::vector<int> TickFrames(Cube::Sequencer& seq, int frames, int* dac = nullptr)
	{
		std::vector<int> ticks;
		int16_t frame[2];
		for (int f = 0; f < frames; ++f)
		{
			writes.clear();
			seq.Render(frame, 1);
			bool tick = false;
			for (const auto& w : writes)
			{
				if (w.kind == 'Y' && w.part == 0 && w.reg == 0x2A) { if (dac) ++*dac; }
				else tick = true;
			}
			if (tick) ticks.push_back(f);
		}
		writes.clear();
		return ticks;
	}

	// Frames of a Timer B period at a raw 26h value
	double Period(int timer) { return (256.0 - timer) * 16128 * 48000 / 53693175; }

	bool Near(double frames, double expected) { return frames > expected - 2 && frames < expected + 2; }

	const std::string rests = "channels:\n  fm1:\n    - {cmd: set_marker_a}\n    - {rest: true, length: 50}\n"
		"    - {cmd: jump_to_marker_a}\n";

	Cube::Samples Wave()
	{
		Cube::Samples samples{};
		samples[1].data.resize(4000);
		for (std::size_t i = 0; i < samples[1].data.size(); ++i) samples[1].data[i] = (i & 8) ? 0xF0 : 0x10;
		samples[1].cycles = 216;
		return samples;
	}

	// Main_CheckOps runs a command (Main) before LoadDacSound (:37-43). The command that ends a mute
	// runs after the tick that fell due meanwhile (Mute_WaitForOp jumps to Main_Loop, :110-124): a
	// stop cuts the sample in progress (StopMusic's ld de,0) but not one that tick asked for.
	bool StopKeepsTheSampleATickAskedFor()
	{
		const std::string music = rests + "  dac:\n    - {rest: true, length: 3}\n    - {sample: 1, length: 50}\n";
		for (const bool muted : {false, true})
		{
			auto seq = Create({{1, music}});
			seq->Load(Wave());
			Command(*seq, 1);
			CHECK(Ticks(*seq, 3).size() == 3);
			if (muted)
			{
				Command(*seq, CUBE_MUTE);
				int dac = 0;
				CHECK(TickFrames(*seq, int(Period(203)) + 10, &dac).empty() && dac == 0);
			}
			else TickFrames(*seq, int(Period(203)) + 10);
			// Unmuted, the fourth tick started the sample already, and the stop cuts it.
			int dac = 0;
			Command(*seq, CUBE_STOP);
			TickFrames(*seq, 9600, &dac);
			CHECK(muted ? dac > 3000 : dac == 0);
		}
		return true;
	}

	// Timer B reloads as it overflows. A PSG FAh (PSG_Set_Timer, :2109-2118) writes 26h during the
	// tick, after that reload: the next tick still comes after the old period.
	bool TempoChangeTakesEffectAnOverflowLater()
	{
		auto seq = Create({{1, "channels:\n  psg1:\n    - {cmd: pan, tempo: 0x80}\n"
			"    - {cmd: volume, envelope: 0, volume: 14}\n    - {note: A4, length: 20}\n"}});
		Command(*seq, 1);
		const auto ticks = TickFrames(*seq, 6000);
		CHECK(ticks.size() >= 4 && ticks[0] == 0);
		CHECK(Near(ticks[1] - ticks[0], Period(203)));
		CHECK(Near(ticks[2] - ticks[1], Period(0x80)));
		CHECK(Near(ticks[3] - ticks[2], Period(0x80)));
		return true;
	}

	// Timer B runs from boot, at the tempo of the boot command's track 20h (init, :16-17): an effect
	// played before any music ticks at it, and a fade-out sent before anything else runs out.
	bool ClockRunsFromBoot()
	{
		const std::string effect = "type: 1\nchannels:\n  fm2:\n" + tone + "    - {note: C4, length: 4}\n    - {note: D4, length: 4}\n";
		for (const bool boot : {false, true})
		{
			auto seq = Create({{0x41, effect}});
			if (boot) seq->Load(0x20, Cube::ReadTrack("tempo: 150\nchannels: {fm1: [{cmd: end}]}", std::nullopt));
			Command(*seq, 0x41);
			const auto ticks = TickFrames(*seq, 3000);
			CHECK(ticks.size() >= 3);
			CHECK(Near(ticks[2] - ticks[1], Period(boot ? 153 : 203)));
		}
		// FDh: twelve steps of 19 ticks, the first after 18, then StopMusic's key-offs on the 228th
		// tick (UpdateSound, :682-697)
		auto seq = Create({});
		Command(*seq, CUBE_FADE_OUT);
		const auto ticks = TickFrames(*seq, int(Period(203) * 230));
		CHECK(ticks.size() == 1 && Near(ticks[0], Period(203) * 227));
		return true;
	}

	// A tick that ends a fade leaves Timer B's flag set (UpdateSound skips YM_LoadTimerB,
	// :692-697), so Main_Loop runs another at once, after Main_CheckOps. After a mute the command
	// that ended it runs between the two: an effect gets its first tick at once, while a music
	// start's YM_LoadTimerB (:460) clears the flag, and its first tick waits for the next overflow.
	bool ResumedCommandRunsBetweenTicks()
	{
		const std::string fm2 = "channels:\n  fm2:\n" + tone + "    - {note: C4, length: 4}\n";
		for (const int command : {0x41, 2})
		{
			auto seq = Create({{1, rests}, {2, fm2}, {0x41, "type: 1\n" + fm2}});
			Command(*seq, 1);
			Command(*seq, CUBE_FADE_OUT);
			// The 228th tick ends the fade (the first comes as rendering starts).
			CHECK(TickFrames(*seq, int(Period(203) * 226.5)).size() == 227);
			Command(*seq, CUBE_MUTE);
			CHECK(TickFrames(*seq, int(Period(203))).empty());
			const auto resumed = Command(*seq, uint8_t(command));
			const Writes key_on{Y(0, 0x28, 0xF1)};
			// StopMusic's key-offs, then the new channel's key-on, or not yet
			CHECK(Contains(resumed, {Y(0, 0x28, 0)}));
			CHECK(Contains(resumed, key_on) == (command == 0x41));
			if (command == 2)
			{
				const auto ticks = Ticks(*seq, 1);
				CHECK(ticks.size() == 1 && Contains(ticks[0], key_on));
			}
		}
		return true;
	}

	// Mute_WaitForOp ends a mute on any command byte (:110-124), one this driver rejects too.
	bool RejectedCommandEndsAMute()
	{
		for (const uint8_t command : {uint8_t(0x7B), uint8_t(0x50)})
		{
			auto seq = Create({{1, rests}});
			Command(*seq, 1);
			Command(*seq, CUBE_MUTE);
			CHECK(TickFrames(*seq, 2000).empty());
			CHECK(seq->Command(command, 0) == (command == 0x50 ? CUBE_INVALID_TRACK : CUBE_UNSUPPORTED));
			CHECK(!TickFrames(*seq, 2000).empty());
		}
		return true;
	}

	// The end of a mute reloads the instruments (Update_YM_InstrumentsLevels, about 35,500 T-states,
	// 10 ms) before the tick that fell due clears Timer B's flag: an overflow meanwhile is lost.
	bool ResumeLosesAnOverflowWhileItReloads()
	{
		for (const int before : {200, 600})
		{
			auto seq = Create({{1, rests}});
			Command(*seq, 1);
			const int period = int(Period(203));
			CHECK(TickFrames(*seq, 100).size() == 1);
			Command(*seq, CUBE_MUTE);
			CHECK(TickFrames(*seq, 2 * period - before - 100).empty());
			const auto resumed = Command(*seq, CUBE_FADE_OUT);
			CHECK(Frequencies(resumed, 0, 0).size() == 1);
			const auto ticks = TickFrames(*seq, 2 * period);
			CHECK(!ticks.empty());
			const double next = 2 * Period(203) - (2 * period - before);
			CHECK(Near(ticks[0], before == 200 ? next + Period(203) : next));
		}
		return true;
	}

	// Load_Music's YM_LoadTimerB (27h=3Ah, :460) clears a Timer B overflow that came while it ran,
	// about 38,500 T-states (11 ms) after it started: that tick is lost, and the new track's first
	// tick comes a period later.
	bool MusicStartLosesAnOverflowWhileItLoads()
	{
		for (const int before : {300, 600})
		{
			auto seq = Create({{1, rests}, {2, rests}});
			Command(*seq, 1);
			const int period = int(Period(203));
			CHECK(TickFrames(*seq, 2 * period - before).size() == 2);
			Command(*seq, 2);
			const auto ticks = TickFrames(*seq, 2 * period + 10);
			CHECK(!ticks.empty());
			// 300 frames are 22,400 T-states: the overflow comes before 26h changes, and its reload
			// keeps the old period.
			const double after = before - (2 * period - Period(203) * 2);
			CHECK(Near(ticks[0], before == 300 ? after + Period(203) : after));
		}
		return true;
	}
}

int main(int argc, char** argv)
{
	if (argc != 2)
	{
		std::cerr << "usage: register_test <assets/audio>\n";
		return 2;
	}
	const std::string dir = std::string(argv[1]) + "/params/";
	instruments = Read(dir + "instruments.yaml");
	parameters = Read(dir + "instrument_params.yaml");
	const std::vector<std::pair<const char*, std::function<bool()>>> tests = {
		{"slide then vibrato", SlideThenVibrato},
		{"rests write the frequency", RestsWriteTheFrequency},
		{"FM4's note goes to FM6's registers", FM4NoteGoesToFM6},
		{"PSG note releases on its last tick", PsgNoteReleasesOnItsLastTick},
		{"PSG envelope keeps its step", PsgEnvelopeKeepsItsStep},
		{"stop leaves the driver ticking", StopLeavesTheDriverTicking},
		{"boot leaves volume 0", BootLeavesVolumeZero},
		{"a stop keeps the sample a tick asked for", StopKeepsTheSampleATickAskedFor},
		{"a tempo change takes effect an overflow later", TempoChangeTakesEffectAnOverflowLater},
		{"the clock runs from boot", ClockRunsFromBoot},
		{"a resumed command runs between ticks", ResumedCommandRunsBetweenTicks},
		{"a rejected command ends a mute", RejectedCommandEndsAMute},
		{"a music start loses an overflow while it loads", MusicStartLosesAnOverflowWhileItLoads},
		{"a resume loses an overflow while it reloads", ResumeLosesAnOverflowWhileItReloads},
	};
	int failed = 0;
	for (const auto& [name, test] : tests)
	{
		std::cerr << name << '\n';
		if (!test())
		{
			std::cerr << "  FAILED\n";
			++failed;
		}
	}
	return failed ? 1 : 0;
}
