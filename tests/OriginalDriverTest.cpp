// Behaviours of Landstalker's own Z80 sound driver (code/audio/sounddrv.asm in the disassembly) that
// the C++ driver reproduces, checked on its output. Line references are to sounddrv.asm.
#include <cube_audio_driver/Driver.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#define CHECK(condition) do { if (!(condition)) { std::cerr << "  " #condition " failed at line " << __LINE__ << '\n'; return false; } } while (false)

namespace
{
	using Driver = std::unique_ptr<CubeDriver, decltype(&Cube_Destroy)>;
	using Pcm = std::vector<int16_t>;
	constexpr int RATE = 48000;

	std::string instruments, parameters;

	std::string Read(const std::string& name)
	{
		std::ifstream file(name, std::ios::binary);
		return {std::istreambuf_iterator<char>{file}, {}};
	}

	// Output frames per tick at a track's tempo (Timer B at tempo + 3)
	double Tick(int tempo = 200)
	{
		return 7.0 * 144 * 16 * (256 - ((tempo + 3) & 255)) * RATE / 53693175;
	}

	// A square wave sample, 16384 bytes of about a second (sample 1)
	std::vector<uint8_t> wave(32768);
	const std::string drums = "samples: [{id: 1, delay: 1, bank: 0, start_addr: 0, length: 16384}]";

	Driver Create(const std::vector<std::pair<int, std::string>>& tracks, bool samples = false, int fade_in = 0x0F)
	{
		Driver driver(Cube_Create(RATE), Cube_Destroy);
		auto* d = driver.get();
		bool ok = Cube_LoadInstruments(d, instruments.data(), instruments.size(), parameters.data(), parameters.size()) == CUBE_OK;
		if (samples)
		{
			ok = ok && Cube_LoadSamples(d, drums.data(), drums.size(), wave.data(), wave.size(), wave.data(), wave.size()) == CUBE_OK;
		}
		for (const auto& [id, yaml] : tracks)
		{
			CubeTrackInfo info{};
			ok = ok && Cube_LoadTrack(d, uint8_t(id), yaml.data(), yaml.size(), &info) == CUBE_OK;
		}
		ok = ok && Cube_SetFadeIn(d, uint8_t(fade_in)) == CUBE_OK;
		if (!ok) std::cerr << "  cannot set up a driver\n";
		return ok ? std::move(driver) : Driver(nullptr, Cube_Destroy);
	}

	Pcm Render(CubeDriver* d, double frames)
	{
		Pcm pcm(2 * std::size_t(frames));
		Cube_Render(d, pcm.data(), pcm.size() / 2);
		return pcm;
	}

	// RMS of one side (0 left, 1 right, 2 both) over frames [from, to)
	double Rms(const Pcm& pcm, double from, double to, int side = 2)
	{
		double sum = 0;
		std::size_t n = 0;
		for (auto i = std::size_t(from); i < std::size_t(to) && 2 * i + 1 < pcm.size(); ++i)
		{
			for (int s = 0; s < 2; ++s)
			{
				if (side == 2 || side == s)
				{
					sum += double(pcm[2 * i + s]) * pcm[2 * i + s];
					++n;
				}
			}
		}
		return n ? std::sqrt(sum / double(n)) : 0;
	}

	// RMS of the change from frame to frame over [from, to): a tone, without the slow decay the
	// output's DC filter leaves after a cut
	double Tone(const Pcm& pcm, double from, double to)
	{
		double sum = 0;
		std::size_t n = 0;
		for (auto i = std::max<std::size_t>(1, std::size_t(from)); i < std::size_t(to) && 2 * i + 1 < pcm.size(); ++i)
		{
			for (int s = 0; s < 2; ++s)
			{
				const double change = double(pcm[2 * i + s]) - pcm[2 * i + s - 2];
				sum += change * change;
				++n;
			}
		}
		return n ? std::sqrt(sum / double(n)) : 0;
	}

	// Silent music: keeps the driver ticking
	const std::string silent = "channels: {fm1: [{cmd: set_marker_a}, {rest: true, length: 50}, {cmd: jump_to_marker_a}]}";

	// A sustained instrument (0Bh: algorithm 7, no decay) on FM1, panned left, and on FM4, panned
	// right, both at volume 15, repeating a note of the given length
	std::string Pair(int length)
	{
		const std::string note = "    - {cmd: set_marker_a}\n    - {note: A4, length: " + std::to_string(length) + "}\n"
			"    - {cmd: jump_to_marker_a}\n";
		return "channels:\n  fm1:\n    - {cmd: instrument, id: 11}\n    - {cmd: volume, volume: 15}\n"
			"    - {cmd: pan, left: true}\n" + note +
			"  fm4:\n    - {cmd: instrument, id: 11}\n    - {cmd: volume, volume: 15}\n"
			"    - {cmd: pan, right: true}\n" + note;
	}

	// M1. A level change (command F0h, and each fade-in step) reloads FM4's and FM5's instrument
	// with CURRENTLY_MANAGING_SFX_TYPE_2 still set from the last tick (:128-178, :735, :1783-1788):
	// they keep their volume unscaled while FM1-FM3 follow the level.
	bool LevelChangeLeavesFM4Unscaled()
	{
		auto driver = Create({{1, Pair(50)}});
		CHECK(driver);
		auto* d = driver.get();
		CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
		auto pcm = Render(d, RATE / 2);
		const double left = Rms(pcm, RATE / 4, RATE / 2, 0), right = Rms(pcm, RATE / 4, RATE / 2, 1);
		std::cerr << "  level 15: left " << left << " right " << right << '\n';
		CHECK(left > 1000 && std::abs(left - right) < left * 0.05);
		CHECK(Cube_Command(d, CUBE_SET_LEVEL, 8) == CUBE_OK);
		pcm = Render(d, RATE / 2);
		const double low = Rms(pcm, 0, RATE / 2, 0), high = Rms(pcm, 0, RATE / 2, 1);
		std::cerr << "  level 8: left " << low << " right " << high << '\n';
		CHECK(low < left / 4 && std::abs(high - right) < right * 0.05);

		// The same through a fade-in, from level 8 one step each 4 ticks
		auto fading = Create({{1, Pair(50)}}, false, 0x18);
		CHECK(fading);
		CHECK(Cube_Command(fading.get(), 1, 0) == CUBE_OK);
		pcm = Render(fading.get(), 12 * Tick());
		const double ramp = Rms(pcm, 5 * Tick(), 12 * Tick(), 0), full = Rms(pcm, 5 * Tick(), 12 * Tick(), 1);
		std::cerr << "  fade-in: left " << ramp << " right " << full << '\n';
		CHECK(ramp < full / 3);
		return true;
	}

	// M2. At the end of a type 2 effect on FM4 or FM5, with the music not playing there, the channel
	// gets the music's instrument at volume 0 (YM2_Parse_LoadSilent, :1326-1349): the effect's
	// release is cut. Here the note keys off as the effect ends (key-off point 0).
	bool EffectEndCutsItsRelease()
	{
		const std::string effect = "type: 2\nchannels:\n  fm4:\n    - {cmd: instrument, id: 11}\n"
			"    - {cmd: volume, volume: 15}\n    - {cmd: key_off, release: 0}\n    - {note: A4, length: 20}\n";
		auto driver = Create({{1, silent}, {0x41, effect}});
		CHECK(driver);
		auto* d = driver.get();
		CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
		CHECK(Cube_Command(d, 0x41, 0) == CUBE_OK);
		const auto pcm = Render(d, 30 * Tick());
		const double sounding = Tone(pcm, 2 * Tick(), 19 * Tick()), ended = Tone(pcm, 20.2 * Tick(), 23 * Tick());
		std::cerr << "  note " << sounding << ", effect ended " << ended << '\n';
		CHECK(sounding > 300 && ended < 10);
		return true;
	}

	// M3. The end of a type 2 effect on FM6 writes no pan (DAC_ParseData_Channel, :1954-1958): the
	// music's DAC samples stay at the effect's pan.
	bool EffectEndKeepsDacPan()
	{
		const std::string music = "channels:\n  dac:\n    - {cmd: pan, right: true}\n    - {cmd: set_marker_a}\n"
			"    - {sample: 1, length: 6}\n    - {cmd: jump_to_marker_a}\n";
		const std::string effect = "type: 2\nchannels:\n  fm6:\n    - {cmd: pan, left: true}\n    - {sample: 1, length: 4}\n";
		auto driver = Create({{1, music}, {0x41, effect}}, true);
		CHECK(driver);
		auto* d = driver.get();
		CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
		auto pcm = Render(d, 20 * Tick());
		CHECK(Rms(pcm, 0, 20 * Tick(), 1) > 1000 && Rms(pcm, 0, 20 * Tick(), 0) < 50);
		CHECK(Cube_Command(d, 0x41, 0) == CUBE_OK);
		pcm = Render(d, 30 * Tick());
		const double left = Rms(pcm, 10 * Tick(), 30 * Tick(), 0), right = Rms(pcm, 10 * Tick(), 30 * Tick(), 1);
		std::cerr << "  after the effect: left " << left << " right " << right << '\n';
		CHECK(left > 1000 && right < 50);
		return true;
	}

	// M4. At the end of a type 2 effect on FM4 or FM5, the music playing there gets its instrument
	// back at its volume unscaled (YM2_Load_Instrument with CURRENTLY_MANAGING_SFX_TYPE_2 set,
	// :1330-1345), and keeps it: note-ons don't reload it.
	bool EffectEndRestoresUnscaled()
	{
		const std::string effect = "type: 2\nchannels:\n  fm4:\n    - {cmd: instrument, id: 11}\n"
			"    - {cmd: volume, volume: 15}\n    - {note: C4, length: 10}\n";
		// Music level 8, no fade-in
		auto driver = Create({{1, Pair(12)}, {0x41, effect}}, false, 0x08);
		CHECK(driver);
		auto* d = driver.get();
		CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
		auto pcm = Render(d, 30 * Tick());
		const double left = Rms(pcm, 2 * Tick(), 30 * Tick(), 0), right = Rms(pcm, 2 * Tick(), 30 * Tick(), 1);
		CHECK(left > 100 && std::abs(left - right) < left * 0.05);
		CHECK(Cube_Command(d, 0x41, 0) == CUBE_OK);
		pcm = Render(d, 60 * Tick());
		const double after = Rms(pcm, 30 * Tick(), 60 * Tick(), 0), louder = Rms(pcm, 30 * Tick(), 60 * Tick(), 1);
		std::cerr << "  before the effect: left " << left << " right " << right << "; after: left " << after
			<< " right " << louder << '\n';
		CHECK(std::abs(after - left) < left * 0.05 && louder > 4 * after);
		return true;
	}

	// M5. Command FFh mutes (every operator's total level at 7Fh, the PSG off) and waits for the next
	// command, which reloads the instruments and carries on (Mute_Sound, :66-124). A second FFh
	// only ends the mute.
	bool MutePauses()
	{
		const std::string music = "channels:\n  fm1:\n    - {cmd: instrument, id: 11}\n    - {cmd: volume, volume: 15}\n"
			"    - {cmd: set_marker_a}\n    - {note: A4, length: 7}\n    - {note: C5, length: 7}\n"
			"    - {note: E5, length: 7}\n    - {cmd: jump_to_marker_a}\n";
		auto driver = Create({{1, music}});
		CHECK(driver);
		auto* d = driver.get();
		CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
		Render(d, 10.5 * Tick());
		CubeChannelEvent before{}, during{}, after{};
		CHECK(Cube_GetChannelEvent(d, 0, 0, &before));
		CHECK(Cube_Command(d, CUBE_MUTE, 0) == CUBE_OK);
		Render(d, RATE / 10);
		auto pcm = Render(d, RATE);
		CHECK(Cube_IsPlaying(d) && Rms(pcm, 0, RATE) < 10);
		CHECK(Cube_GetChannelEvent(d, 0, 0, &during) && during.index == before.index);
		CHECK(Cube_Command(d, CUBE_SET_LEVEL, 15) == CUBE_OK);
		pcm = Render(d, 10 * Tick());
		CHECK(Rms(pcm, 0, 10 * Tick()) > 1000);
		CHECK(Cube_GetChannelEvent(d, 0, 0, &after) && after.index != before.index);
		CHECK(Cube_Command(d, CUBE_MUTE, 0) == CUBE_OK);
		Render(d, RATE / 10);
		CHECK(Rms(Render(d, RATE / 2), 0, RATE / 2) < 10);
		CHECK(Cube_Command(d, CUBE_MUTE, 0) == CUBE_OK);
		CHECK(Rms(Render(d, RATE / 2), 0, RATE / 2) > 1000);
		return true;
	}

	// M6. The music's DAC channel only starts (or stops) a sample at music level 15 and before the
	// third fade step (DAC_SetNewSample, :842-851).
	bool MusicSamplesNeedFullLevel()
	{
		const std::string music = "channels:\n  dac:\n    - {cmd: set_marker_a}\n    - {sample: 1, length: 6}\n"
			"    - {cmd: jump_to_marker_a}\n";
		auto full = Create({{1, music}}, true);
		auto low = Create({{1, music}}, true, 0x0E);
		CHECK(full && low);
		CHECK(Cube_Command(full.get(), 1, 0) == CUBE_OK && Cube_Command(low.get(), 1, 0) == CUBE_OK);
		const double loud = Rms(Render(full.get(), 20 * Tick()), 0, 20 * Tick());
		const double quiet = Rms(Render(low.get(), 20 * Tick()), 0, 20 * Tick());
		std::cerr << "  level 15: " << loud << ", level 14: " << quiet << '\n';
		CHECK(loud > 1000 && quiet < 50);
		// From the third fade step (19 ticks each) no new sample starts, nor does one stop.
		CHECK(Cube_Command(full.get(), CUBE_FADE_OUT, 0) == CUBE_OK);
		auto pcm = Render(full.get(), RATE * 3);
		CHECK(Rms(pcm, 50 * Tick(), 56 * Tick()) > 1000);
		// The sample started before the third step plays to its end (a second), then nothing.
		CHECK(Rms(pcm, 58 * Tick() + RATE, RATE * 3) < 50);
		return true;
	}

	// M7. A track's start turns the DAC on (Load_Music, :390-391), with an effect playing too:
	// FM6's own tone stops.
	bool MusicStartEnablesDac()
	{
		const std::string effect = "type: 2\nchannels: {fm4: [{rest: true, length: 100}]}";
		auto driver = Create({{1, silent}, {0x41, effect}});
		CHECK(driver);
		auto* d = driver.get();
		// A tone on FM6, panned left, with the DAC off
		auto write = [&](int reg, int value) { Cube_WriteYM2612(d, 1, uint8_t(reg), uint8_t(value)); };
		Cube_WriteYM2612(d, 0, 0x2B, 0);
		for (int offset = 0; offset < 16; offset += 4)
		{
			write(0x32 + offset, 1);
			write(0x42 + offset, offset == 12 ? 0 : 127);
			write(0x52 + offset, 31);
		}
		write(0xB2, 7);
		write(0xB6, 0x80);
		write(0xA6, 0x24);
		write(0xA2, 0x3B);
		Cube_WriteYM2612(d, 0, 0x28, 0xF6);
		CHECK(Rms(Render(d, RATE / 10), 0, RATE / 10, 0) > 1000);
		CHECK(Cube_Command(d, 0x41, 0) == CUBE_OK);
		CHECK(Rms(Render(d, RATE / 10), 0, RATE / 10, 0) > 1000);
		CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
		Render(d, RATE / 10);
		CHECK(Rms(Render(d, RATE / 10), 0, RATE / 10, 0) < 50);
		return true;
	}

	// M8. Command FEh stops any DAC sample in progress, the music's too while an effect plays: it
	// returns to Main_CheckOps with de, the DAC byte count, at 0 (:634, :37-47).
	bool StopCutsMusicSample()
	{
		const std::string music = "channels: {dac: [{sample: 1, length: 200}]}";
		const std::string effect = "type: 2\nchannels: {fm4: [{rest: true, length: 100}]}";
		auto driver = Create({{1, music}, {0x41, effect}}, true);
		CHECK(driver);
		auto* d = driver.get();
		CHECK(Cube_Command(d, 1, 0) == CUBE_OK && Cube_Command(d, 0x41, 0) == CUBE_OK);
		CHECK(Rms(Render(d, RATE / 5), 0, RATE / 5) > 1000);
		CHECK(Cube_Command(d, CUBE_STOP, 0) == CUBE_OK && Cube_IsPlaying(d));
		Render(d, RATE / 10);
		CHECK(Rms(Render(d, RATE / 5), 0, RATE / 5) < 50);
		return true;
	}

	// M9. A chip reset (here: new instruments loaded while a track plays) takes no chip sample: it
	// doesn't shift what follows.
	bool ResetTakesNoSample()
	{
		const std::string music = "channels:\n  fm1:\n    - {cmd: instrument, id: 9}\n    - {cmd: volume, volume: 15}\n"
			"    - {note: C4, length: 30}\n    - {note: E4, length: 30}\n";
		auto once = Create({{1, music}}), twice = Create({{1, music}});
		CHECK(once && twice);
		CHECK(Cube_Command(twice.get(), 1, 0) == CUBE_OK && Cube_IsPlaying(twice.get()));
		CHECK(Cube_LoadInstruments(twice.get(), instruments.data(), instruments.size(), parameters.data(), parameters.size()) == CUBE_OK);
		CHECK(!Cube_IsPlaying(twice.get()));
		CHECK(Cube_Command(once.get(), 1, 0) == CUBE_OK && Cube_Command(twice.get(), 1, 0) == CUBE_OK);
		CHECK(Render(once.get(), RATE) == Render(twice.get(), RATE));
		return true;
	}

	// An instrument command only records the instrument (YM1_SetChannelInstrument, :1647-1649): a
	// channel's next notes keep the instrument the last volume command loaded (note-ons write only
	// the pitch and the key, :1032-1080).
	bool NotesKeepLoadedInstrument()
	{
		const std::string head = "channels:\n  fm1:\n    - {cmd: instrument, id: 11}\n    - {cmd: volume, volume: 15}\n"
			"    - {note: C4, length: 20}\n";
		auto changed = Create({{1, head + "    - {cmd: instrument, id: 9}\n    - {note: C4, length: 20}\n"}});
		auto same = Create({{1, head + "    - {note: C4, length: 20}\n"}});
		CHECK(changed && same);
		CHECK(Cube_Command(changed.get(), 1, 0) == CUBE_OK && Cube_Command(same.get(), 1, 0) == CUBE_OK);
		CHECK(Render(changed.get(), 35 * Tick()) == Render(same.get(), 35 * Tick()));
		return true;
	}

	// The end of an FM channel's stream keys nothing off: the channel gets its instrument at volume
	// 0 (YM1_Parse_TrackDone, :958-962), cutting the note's release.
	bool StreamEndCutsRelease()
	{
		const std::string music = "channels:\n  fm1:\n    - {cmd: instrument, id: 11}\n    - {cmd: volume, volume: 15}\n"
			"    - {cmd: key_off, release: 0}\n    - {note: A4, length: 20}\n"
			"  fm2:\n    - {cmd: set_marker_a}\n    - {rest: true, length: 50}\n    - {cmd: jump_to_marker_a}\n";
		auto driver = Create({{1, music}});
		CHECK(driver);
		CHECK(Cube_Command(driver.get(), 1, 0) == CUBE_OK);
		const auto pcm = Render(driver.get(), 30 * Tick());
		const double sounding = Tone(pcm, 2 * Tick(), 19 * Tick()), ended = Tone(pcm, 20.2 * Tick(), 23 * Tick());
		std::cerr << "  note " << sounding << ", ended " << ended << '\n';
		CHECK(sounding > 300 && ended < 10);
		return true;
	}

	// A fade step's level reaches the FM channels on the step's last tick, when FADE_OUT_TIMER runs
	// out, still at the previous step's count (UpdateSound, :682-702; YM1_WriteFreqLo, :1247-1251):
	// for 18 ticks after the first step the FM level stays where it was.
	bool FadeStepsReachFMLate()
	{
		const std::string music = "channels:\n  fm1:\n    - {cmd: instrument, id: 11}\n    - {cmd: volume, volume: 15}\n"
			"    - {cmd: key_off, release: 0, hold: true}\n    - {cmd: set_marker_a}\n    - {note: A4, length: 200}\n"
			"    - {cmd: jump_to_marker_a}\n";
		auto driver = Create({{1, music}});
		CHECK(driver);
		auto* d = driver.get();
		CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
		// The fade's first tick is the track's 11th; its first step comes on the 29th, reaching FM1
		// on the 47th.
		Render(d, 10 * Tick() + 100);
		CHECK(Cube_Command(d, CUBE_FADE_OUT, 0) == CUBE_OK);
		const auto pcm = Render(d, 50 * Tick());
		const double start = 10 * Tick() + 100;
		const double first = Rms(pcm, 12 * Tick() - start, 28 * Tick() - start),
			second = Rms(pcm, 30 * Tick() - start, 46 * Tick() - start),
			third = Rms(pcm, 48 * Tick() - start, 60 * Tick() - start);
		std::cerr << "  fade: " << first << ", " << second << ", " << third << '\n';
		CHECK(std::abs(second - first) < first * 0.02 && third < second * 0.85);
		return true;
	}

	// The fade-in counter runs every tick from the track's start (UpdateSound, :652-668): after a
	// level change, the next step comes when it reaches the rate again, not a whole rate later.
	bool FadeInKeepsItsPhase()
	{
		// Level 15 at the start, a step every 8 ticks
		auto early = Create({{1, Pair(100)}}, false, 0x2F), late = Create({{1, Pair(100)}}, false, 0x2F);
		CHECK(early && late);
		CHECK(Cube_Command(early.get(), 1, 0) == CUBE_OK && Cube_Command(late.get(), 1, 0) == CUBE_OK);
		// Level 10 during the counter's 3rd and its 6th tick of a round: both step up on its 8th.
		const auto first = std::size_t(18.5 * Tick()), second = std::size_t(21.5 * Tick());
		Render(early.get(), double(first));
		Render(late.get(), double(second));
		CHECK(Cube_Command(early.get(), CUBE_SET_LEVEL, 10) == CUBE_OK);
		Render(early.get(), double(second - first));
		CHECK(Cube_Command(late.get(), CUBE_SET_LEVEL, 10) == CUBE_OK);
		// (Sample for sample but for what the DC filter keeps of their different past.)
		const auto a = Render(early.get(), 30 * Tick()), b = Render(late.get(), 30 * Tick());
		int most = 0;
		for (auto i = std::size_t(10 * Tick()) * 2; i < a.size(); ++i) most = std::max(most, std::abs(a[i] - b[i]));
		std::cerr << "  largest difference " << most << '\n';
		CHECK(most <= 4);
		return true;
	}

	// The tick that ends a fade parses no channel and skips YM_LoadTimerB (:694-697): Timer B's flag
	// stays set and the next tick runs at once. A type 2 effect playing on loses no tick.
	bool FadeEndLosesNoTick()
	{
		std::string effect = "type: 2\nchannels:\n  fm4:\n";
		for (int i = 0; i < 300; ++i) effect += "    - {rest: true, length: 1}\n";
		auto faded = Create({{1, silent}, {0x41, effect}}), steady = Create({{1, silent}, {0x41, effect}});
		CHECK(faded && steady);
		for (auto* d : {faded.get(), steady.get()})
		{
			CHECK(Cube_Command(d, 1, 0) == CUBE_OK && Cube_Command(d, 0x41, 0) == CUBE_OK);
		}
		CHECK(Cube_Command(faded.get(), CUBE_FADE_OUT, 0) == CUBE_OK);
		Render(faded.get(), 240 * Tick());
		Render(steady.get(), 240 * Tick());
		CubeChannelEvent a{}, b{};
		CHECK(Cube_GetChannelEvent(faded.get(), 3, 0, &a) && Cube_GetChannelEvent(steady.get(), 3, 0, &b));
		std::cerr << "  effect event after the fade " << a.index << ", without " << b.index << '\n';
		CHECK(a.index == b.index);
		return true;
	}

	// The DAC streams whatever sample was last started until it ends (Main_Loop, :23-60): the end of
	// a type 2 effect's FM6 stream doesn't stop its sample (:1954-1958), but for its key-off point.
	bool EffectSamplePlaysOn()
	{
		const std::string effect = "type: 2\nchannels: {fm6: [{cmd: key_off, release: 0, hold: true}, {sample: 1, length: 2}]}";
		auto driver = Create({{1, silent}, {0x41, effect}}, true);
		CHECK(driver);
		auto* d = driver.get();
		CHECK(Cube_Command(d, 1, 0) == CUBE_OK && Cube_Command(d, 0x41, 0) == CUBE_OK);
		const auto pcm = Render(d, RATE / 2);
		CHECK(Rms(pcm, 10 * Tick(), RATE / 2) > 1000);
		return true;
	}

	// A track's start leaves a channel's instrument, key-off point, last length and vibrato as the
	// last track left them (Load_Music_Channels, :407-438).
	bool TracksInheritChannelState()
	{
		const std::string first = "channels:\n  fm1:\n    - {cmd: instrument, id: 11}\n    - {cmd: volume, volume: 15}\n"
			"    - {cmd: key_off, release: 3}\n    - {note: A4, length: 9}\n";
		// (A track's start leaves FM1-FM5 at volume 0: StopMusic, :568-589.)
		const std::string second = "channels:\n  fm1:\n    - {cmd: volume, volume: 15}\n    - {note: C4}\n    - {note: E4}\n"
			"    - {note: G4}\n";
		const std::string spelled = "channels:\n  fm1:\n    - {cmd: instrument, id: 11}\n    - {cmd: volume, volume: 15}\n"
			"    - {cmd: key_off, release: 3}\n    - {note: C4, length: 9}\n    - {note: E4}\n    - {note: G4}\n";
		auto inherited = Create({{1, first}, {2, second}}), explicit_ = Create({{1, first}, {2, spelled}});
		CHECK(inherited && explicit_);
		for (auto* d : {inherited.get(), explicit_.get()})
		{
			CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
			Render(d, 4 * Tick());
			CHECK(Cube_Command(d, 2, 0) == CUBE_OK);
		}
		CHECK(Render(inherited.get(), 35 * Tick()) == Render(explicit_.get(), 35 * Tick()));
		return true;
	}

	// Timer B runs on through a track's start (Load_Music only writes its value, :392-397): the new
	// track's first tick comes when the playing one's next would have (here 12 ms on, after the
	// 11 ms Load_Music takes, in which it would be lost).
	bool TrackStartKeepsTickPhase()
	{
		const std::string tone = "channels:\n  fm1:\n    - {cmd: instrument, id: 11}\n    - {cmd: volume, volume: 15}\n"
			"    - {note: A4, length: 50}\n";
		auto driver = Create({{1, silent}, {2, tone}});
		CHECK(driver);
		auto* d = driver.get();
		CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
		Render(d, 10.25 * Tick());
		CHECK(Cube_Command(d, 2, 0) == CUBE_OK);
		const auto pcm = Render(d, Tick());
		CHECK(Rms(pcm, 0, 0.7 * Tick()) < 10 && Rms(pcm, 0.8 * Tick(), Tick()) > 1000);
		return true;
	}
}

int main(int argc, char** argv)
{
	if (argc != 2)
	{
		std::cerr << "usage: original_driver_test <assets/audio>\n";
		return 2;
	}
	const std::string dir = std::string(argv[1]) + "/params/";
	instruments = Read(dir + "instruments.yaml");
	parameters = Read(dir + "instrument_params.yaml");
	for (std::size_t i = 0; i < wave.size(); ++i) wave[i] = (i & 16) ? 250 : 5;
	const std::vector<std::pair<const char*, std::function<bool()>>> tests = {
		{"level change leaves FM4 unscaled", LevelChangeLeavesFM4Unscaled},
		{"effect end cuts its release", EffectEndCutsItsRelease},
		{"effect end keeps the DAC pan", EffectEndKeepsDacPan},
		{"effect end restores the music unscaled", EffectEndRestoresUnscaled},
		{"mute pauses", MutePauses},
		{"music samples need full level", MusicSamplesNeedFullLevel},
		{"music start enables the DAC", MusicStartEnablesDac},
		{"stop cuts the music's sample", StopCutsMusicSample},
		{"reset takes no sample", ResetTakesNoSample},
		{"notes keep the loaded instrument", NotesKeepLoadedInstrument},
		{"stream end cuts the release", StreamEndCutsRelease},
		{"fade steps reach FM late", FadeStepsReachFMLate},
		{"fade-in keeps its phase", FadeInKeepsItsPhase},
		{"fade end loses no tick", FadeEndLosesNoTick},
		{"effect sample plays on", EffectSamplePlaysOn},
		{"tracks inherit channel state", TracksInheritChannelState},
		{"track start keeps the tick phase", TrackStartKeepsTickPhase},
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
