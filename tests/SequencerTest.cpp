#include <cube_audio_driver/Driver.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#define CHECK(condition) do { if (!(condition)) { std::cerr << #condition << " failed at " << __LINE__ << '\n'; return 1; } } while (false)

namespace
{
	std::string Read(const std::string& name)
	{
		std::ifstream file(name, std::ios::binary);
		return {std::istreambuf_iterator<char>{file}, {}};
	}

	bool Audible(const std::vector<int16_t>& samples)
	{
		return std::any_of(samples.begin(), samples.end(), [](int s) { return s > 100 || s < -100; });
	}
}

int main(int argc, char** argv)
{
	CHECK(argc == 3);
	const std::string dir = std::string(argv[1]) + "/";
	const auto instruments = Read(dir + "params/instruments.yaml");
	const auto parameters = Read(dir + "params/instrument_params.yaml");
	const auto music = Read(dir + "music/music00.yaml");
	using Driver = std::unique_ptr<CubeDriver, decltype(&Cube_Destroy)>;
	Driver first(Cube_Create(48000), Cube_Destroy);
	Driver second(Cube_Create(48000), Cube_Destroy);
	auto* d = first.get();
	auto load = [](CubeDriver* driver, uint8_t id, const std::string& yaml)
	{
		CubeTrackInfo info{};
		return Cube_LoadTrack(driver, id, yaml.data(), yaml.size(), &info);
	};
	for (auto* driver : {d, second.get()})
	{
		CHECK(Cube_LoadInstruments(driver, instruments.data(), instruments.size(),
			parameters.data(), parameters.size()) == CUBE_OK);
		CHECK(load(driver, 1, music) == CUBE_OK);
		CHECK(Cube_Command(driver, 1, 0) == CUBE_OK);
	}
	std::vector<int16_t> reference(96000), split(reference.size());
	CHECK(Cube_Render(d, reference.data(), 48000) == CUBE_OK);
	CHECK(Audible(reference) && Cube_IsPlaying(d));
	for (int pos = 0; pos < 48000; pos += 137)
	{
		CHECK(Cube_Render(second.get(), split.data() + 2 * pos, std::min(137, 48000 - pos)) == CUBE_OK);
	}
	CHECK(split == reference);
	CHECK(load(d, 1, "channels: {fm1: [{cmd: bogus}]}") == CUBE_INVALID_TRACK);
	CHECK(Cube_IsPlaying(d));
	// A mute silences the music but keeps it, paused, until the next command.
	// (The cut leaves the output's DC filter a moment to settle.)
	CHECK(Cube_Command(d, CUBE_MUTE, 0) == CUBE_OK && Cube_IsPlaying(d));
	CHECK(Cube_Render(d, split.data(), 4800) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && !Audible(split));
	CHECK(Cube_Command(d, CUBE_STOP, 0) == CUBE_OK && !Cube_IsPlaying(d));

	// Two passes of two inherited-length notes, preceded by a zero-time slide setup.
	const std::string phrase = R"(tempo: 186
channels:
  fm1:
    - {cmd: instrument, id: 9}
    - {cmd: volume, volume: 15}
    - {note: D3, length: 0}
    - {cmd: key_off, portamento_speed: 4}
    - {cmd: begin_loop, count: 2}
    - {note: E3, length: 2}
    - {note: F3}
    - {cmd: end_loop}
    - {cmd: end}
)";
	CHECK(load(d, 64, phrase) == CUBE_OK);
	CHECK(Cube_Command(d, 64, 0) == CUBE_OK);
	// Eight ticks of notes, the end read on the ninth. The driver's tick clock runs on from the
	// last track, as the Z80's Timer B does, so the first comes up to a period after the start.
	constexpr int period = (48000LL * 7 * 2304 * 67 + 53693174) / 53693175;
	constexpr int frames = (8LL * 48000 * 7 * 2304 * 67 + 53693174) / 53693175;
	int played = 0;
	while (Cube_IsPlaying(d) && played <= frames + period)
	{
		CHECK(Cube_Render(d, split.data(), 1) == CUBE_OK);
		++played;
	}
	CHECK(played >= frames && played <= frames + period);

	const std::string psg = R"(tempo: 250
channels:
  psg1:
    - {cmd: volume, envelope: 0, volume: 14}
    - {cmd: set_marker_a}
    - {note: A4, length: 24}
    - {cmd: jump_to_marker_a}
)";
	CHECK(load(d, 2, psg) == CUBE_OK);
	CHECK(Cube_Command(d, 2, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && Audible(split));
	CHECK(Cube_Command(d, CUBE_SET_LEVEL, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK);
	CHECK(std::all_of(split.end() - 1000, split.end(), [](int value) { return value == 0; }));
	CHECK(Cube_Command(d, CUBE_SET_LEVEL, 15) == CUBE_OK);
	CHECK(Cube_Command(d, CUBE_FADE_OUT, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && !Cube_IsPlaying(d));
	// Restarting a PSG effect while it sounds doesn't silence it until the effect's first tick
	// (the Z80 driver writes nothing to the chip then): every stretch of the left channel just
	// after the restart, a little over a period of the tone, still swings as the tone does (a
	// muted channel decays towards silence through the DC filter instead). An effect keeps the
	// running tempo, the last track's (Load_SFX writes no timer): here about a millisecond a tick.
	const std::string blip = R"(type: 1
tempo: 150
channels:
  psg1:
    - {cmd: volume, envelope: 0, volume: 14}
    - {note: A4, length: 250}
)";
	CHECK(load(d, 66, blip) == CUBE_OK);
	CHECK(Cube_Command(d, CUBE_STOP, 0) == CUBE_OK);
	CHECK(Cube_Command(d, 66, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 4000) == CUBE_OK && Audible(split));
	CHECK(Cube_Command(d, 66, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 2048) == CUBE_OK);
	for (int start = 0; start + 128 <= 2048; start += 128)
	{
		int low = 0, high = 0;
		for (int frame = start; frame < start + 128; ++frame)
		{
			low = std::min<int>(low, split[2 * frame]);
			high = std::max<int>(high, split[2 * frame]);
		}
		CHECK(high - low > 2500);
	}
	CHECK(Cube_Command(d, CUBE_STOP, 0) == CUBE_OK);
	CHECK(load(d, 3, "autofade: 4\n" + psg) == CUBE_OK);
	CHECK(Cube_Command(d, 3, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && !Cube_IsPlaying(d));

	// Real exports exercise both the FM overlay and the PSG cursor effect.
	for (const auto& [file, expected] : {std::pair{"sfx01.yaml", 2}, std::pair{"sfx02.yaml", 1}})
	{
		const auto yaml = Read(dir + "sfx/" + file);
		CubeTrackInfo info{};
		uint8_t type = 0;
		CHECK(Cube_LoadStandalone(d, yaml.data(), yaml.size(), &info, &type) == CUBE_OK);
		CHECK(type == expected);
		CHECK(Cube_Command(d, CUBE_PLAY_FIRST_SFX, 0) == CUBE_OK);
		CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && Audible(split));
		CHECK(!Cube_IsPlaying(d));
		CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
		CHECK(Cube_Command(d, CUBE_PLAY_FIRST_SFX, 0) == CUBE_OK);
		CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && Cube_IsPlaying(d));
		CHECK(split != reference);
		CHECK(Cube_Command(d, CUBE_STOP, 0) == CUBE_OK);
	}

	const std::string fx = R"(type: 2
channels:
  fm4:
    - {cmd: instrument, id: 9}
    - {cmd: volume, volume: 15}
    - {cmd: pan, left: true}
    - {note: C4, length: 4}
)";
	CHECK(load(d, 65, fx) == CUBE_OK);
	// The stop leaves the chips as they were (release tails, the DAC's last byte): let them settle.
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK);
	CHECK(Cube_Command(d, 65, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && Audible(split));
	CHECK(!Cube_IsPlaying(d));
	for (int i = 1; i < 96000; i += 2) CHECK(split[i] == 0);
	CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
	CHECK(Cube_Command(d, 65, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && Cube_IsPlaying(d));

	// The warp pad sound (sfx 4D) swells: twelve short notes at rising volume on an instrument that
	// decays fast, each with release point 0, so each note's key-off and the next note's key-on
	// land in the same tick. Every note restarts at full level (as in the Z80 driver), so the
	// effect's middle is far louder than its first note, instead of that note's decay.
	{
		Driver warp(Cube_Create(48000), Cube_Destroy);
		CHECK(Cube_LoadInstruments(warp.get(), instruments.data(), instruments.size(),
			parameters.data(), parameters.size()) == CUBE_OK);
		CHECK(load(warp.get(), 0x4D, Read(dir + "sfx/sfx0D.yaml")) == CUBE_OK);
		CHECK(Cube_Command(warp.get(), 0x4D, 0) == CUBE_OK);
		std::vector<int16_t> pcm(2 * 48000);
		CHECK(Cube_Render(warp.get(), pcm.data(), 48000) == CUBE_OK);
		auto rms = [&](double from, double to)
		{
			double sum = 0;
			const auto first = std::size_t(from * 48000) * 2, last = std::size_t(to * 48000) * 2;
			for (auto i = first; i < last; ++i) sum += double(pcm[i]) * pcm[i];
			return std::sqrt(sum / double(last - first));
		};
		std::cerr << "warp: start " << rms(0.05, 0.15) << " middle " << rms(0.35, 0.55) << '\n';
		CHECK(rms(0.35, 0.55) > 2 * rms(0.05, 0.15));
	}

	// A type 2 effect plays on through the start of a track (Load_Music -> StopMusic leaves the
	// effect channels alone, sounddrv.asm:568-643), at its own volume whatever the music level and
	// fade (YM2_Load_Instrument, :1780-1788). The effect and tracks share a tempo, so a track started
	// under the effect leaves its ticks where they were.
	{
		const std::string effect = R"(type: 2
channels:
  fm4:
    - {cmd: instrument, id: 9}
    - {cmd: volume, volume: 15}
    - {note: C4, length: 40}
)";
		const std::string silent = R"(channels:
  fm1:
    - {cmd: set_marker_a}
    - {rest: true, length: 50}
    - {cmd: jump_to_marker_a}
)";
		const std::string backing = silent + R"(  fm4:
    - {cmd: instrument, id: 9}
    - {cmd: volume, volume: 15}
    - {cmd: pan, left: false, right: true}
    - {cmd: set_marker_a}
    - {note: E4, length: 6}
    - {cmd: jump_to_marker_a}
)";
		auto create = [&]
		{
			Driver driver(Cube_Create(48000), Cube_Destroy);
			Cube_LoadInstruments(driver.get(), instruments.data(), instruments.size(), parameters.data(), parameters.size());
			load(driver.get(), 0x41, effect);
			load(driver.get(), 1, silent);
			load(driver.get(), 2, backing);
			return driver;
		};
		auto rms = [](const std::vector<int16_t>& pcm, std::size_t from, std::size_t to, int side)
		{
			double sum = 0;
			for (auto i = from; i < to; ++i) sum += double(pcm[2 * i + side]) * pcm[2 * i + side];
			return std::sqrt(sum / double(to - from));
		};
		auto both = [&](const std::vector<int16_t>& pcm, std::size_t from, std::size_t to)
		{
			return std::hypot(rms(pcm, from, to, 0), rms(pcm, from, to, 1));
		};

		// The effect alone, its 40 ticks taking about 0.64 seconds
		auto alone = create();
		std::vector<int16_t> reference(2 * 72000);
		CHECK(Cube_Command(alone.get(), 0x41, 0) == CUBE_OK);
		CHECK(Cube_Render(alone.get(), reference.data(), 72000) == CUBE_OK);
		const double level = both(reference, 0, 28800);
		CHECK(level > 1000 && rms(reference, 9000, 28800, 0) > 1000);

		// A track starting 0.19 seconds in leaves the effect sample for sample as it was to its end,
		// then gets FM4 back with its own instrument and pan (right only).
		auto over = create();
		std::vector<int16_t> pcm(reference.size());
		CHECK(Cube_Command(over.get(), 0x41, 0) == CUBE_OK);
		CHECK(Cube_Render(over.get(), pcm.data(), 9000) == CUBE_OK);
		CHECK(Cube_Command(over.get(), 2, 0) == CUBE_OK);
		CHECK(Cube_Render(over.get(), pcm.data() + 2 * 9000, 72000 - 9000) == CUBE_OK);
		CHECK(std::equal(pcm.begin(), pcm.begin() + 2 * 28800, reference.begin()));
		const double left = rms(pcm, 48000, 72000, 0), right = rms(pcm, 48000, 72000, 1);
		std::cerr << "after the effect: left " << left << " right " << right << '\n';
		CHECK(right > 1000 && left * 20 < right);

		// A track started with the effect and stopped part way through it (command FEh): the effect
		// sounds sample for sample as alone, the track's FM4 being covered from the start. A track's
		// start runs StopMusic (instruments at volume 0, keys off), so the effect alone follows a stop.
		auto primed = create();
		CHECK(Cube_Command(primed.get(), CUBE_STOP, 0) == CUBE_OK);
		CHECK(Cube_Command(primed.get(), 0x41, 0) == CUBE_OK);
		CHECK(Cube_Render(primed.get(), reference.data(), 48000) == CUBE_OK);
		auto stopped = create();
		CHECK(Cube_Command(stopped.get(), 2, 0) == CUBE_OK);
		CHECK(Cube_Command(stopped.get(), 0x41, 0) == CUBE_OK);
		CHECK(Cube_Render(stopped.get(), pcm.data(), 9000) == CUBE_OK);
		CHECK(Cube_Command(stopped.get(), CUBE_STOP, 0) == CUBE_OK);
		CHECK(Cube_Render(stopped.get(), pcm.data() + 2 * 9000, 48000 - 9000) == CUBE_OK);
		CHECK(std::equal(pcm.begin(), pcm.begin() + 2 * 28800, reference.begin()));

		// Over a silent track at music level 0, the effect sounds sample for sample as alone, to its
		// end.
		auto quiet = create();
		CHECK(Cube_SetFadeIn(quiet.get(), 0) == CUBE_OK);
		CHECK(Cube_Command(quiet.get(), 1, 0) == CUBE_OK);
		CHECK(Cube_Command(quiet.get(), 0x41, 0) == CUBE_OK);
		CHECK(Cube_Render(quiet.get(), pcm.data(), 48000) == CUBE_OK);
		CHECK(std::equal(pcm.begin(), pcm.begin() + 2 * 28800, reference.begin()));

		// Two seconds into a fade (six of its twelve steps), as loud as alone too. The fade then
		// ends under the effect, which plays on.
		auto fading = create();
		CHECK(Cube_Command(fading.get(), 1, 0) == CUBE_OK);
		CHECK(Cube_Command(fading.get(), CUBE_FADE_OUT, 0) == CUBE_OK);
		std::vector<int16_t> lead(2 * 96000);
		CHECK(Cube_Render(fading.get(), lead.data(), 96000) == CUBE_OK);
		CHECK(Cube_Command(fading.get(), 0x41, 0) == CUBE_OK);
		CHECK(Cube_Render(fading.get(), pcm.data(), 48000) == CUBE_OK);
		const double faded = both(pcm, 0, 28800);
		std::cerr << "effect alone " << level << ", during a fade " << faded << '\n';
		CHECK(std::abs(faded - level) < level * 0.03);
		CHECK(Cube_Render(fading.get(), lead.data(), 96000) == CUBE_OK && !Cube_IsPlaying(fading.get()));
	}

	const std::string directory = "samples: [{id: 1, delay: 1, bank: 0, start_addr: 0, length: 64}]";
	std::array<uint8_t, 64> pcm{};
	for (int i = 0; i < 64; ++i) pcm[i] = (i & 8) ? 250 : 5;
	CHECK(Cube_LoadSamples(d, directory.data(), directory.size(), pcm.data(), 63, pcm.data(), 64) == CUBE_INVALID_BANK);
	CHECK(Cube_LoadSamples(d, directory.data(), directory.size(), pcm.data(), 64, pcm.data(), 64) == CUBE_OK);
	CHECK(load(d, 4, "channels: {dac: [{sample: 1, length: 2}]}") == CUBE_OK);
	CHECK(Cube_UsesSamples(d, 4) && !Cube_UsesSamples(d, 1));
	CHECK(Cube_Command(d, 4, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && Audible(split));
	CHECK(!Cube_IsPlaying(d));

	CHECK(load(d, 5, "channels: {fm1: [{cmd: set_marker_a}, {cmd: jump_to_marker_a}]}") == CUBE_OK);
	CHECK(Cube_Command(d, 5, 0) == CUBE_OK);
	// (Its first tick comes when the running clock's next does.)
	CHECK(Cube_Render(d, split.data(), 4800) == CUBE_OK && !Cube_IsPlaying(d));
	CHECK(Cube_LoadDirectory(d, argv[2]) == CUBE_OK);
	CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && Audible(split));
	CHECK(Cube_LoadDirectory(d, "missing-directory") == CUBE_INVALID_BANK);
	CHECK(Cube_IsPlaying(d));
	CHECK(Cube_Command(d, 2, 0) == CUBE_INVALID_TRACK);
	CHECK(Cube_Command(d, 65, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && Cube_IsPlaying(d));

	// Command FEh cuts a DAC sample in progress, a type 2 effect's too: StopMusic returns to
	// Main_CheckOps with de, the DAC byte count, at 0 (sounddrv.asm:634, :37-47). So does a music
	// start (NEW_SAMPLE_TO_LOAD = FEh, :458-459). The end of a fade leaves it playing (UpdateSound
	// keeps de, :648-650).
	{
		const std::string drums = "samples: [{id: 1, delay: 1, bank: 0, start_addr: 0, length: 16384}]";
		std::vector<uint8_t> wave(32768);
		for (std::size_t i = 0; i < wave.size(); ++i) wave[i] = (i & 16) ? 250 : 5;
		const std::string effect = "type: 2\nchannels: {fm6: [{sample: 1, length: 200}]}";
		const std::string silent = "channels: {fm1: [{cmd: set_marker_a}, {rest: true, length: 50}, {cmd: jump_to_marker_a}]}";
		auto create = [&]
		{
			Driver driver(Cube_Create(48000), Cube_Destroy);
			const bool loaded = Cube_LoadInstruments(driver.get(), instruments.data(), instruments.size(),
				parameters.data(), parameters.size()) == CUBE_OK &&
				Cube_LoadSamples(driver.get(), drums.data(), drums.size(), wave.data(), wave.size(), wave.data(),
				wave.size()) == CUBE_OK && load(driver.get(), 0x41, effect) == CUBE_OK && load(driver.get(), 1, silent) == CUBE_OK;
			return loaded ? std::move(driver) : Driver(nullptr, Cube_Destroy);
		};
		CHECK(create() != nullptr);
		// The music alone fades out within this many frames
		std::size_t faded = 0;
		{
			auto driver = create();
			Cube_Command(driver.get(), 1, 0);
			Cube_Command(driver.get(), CUBE_FADE_OUT, 0);
			std::vector<int16_t> chunk(2 * 480);
			while (Cube_IsPlaying(driver.get()) && faded < 48000 * 10)
			{
				Cube_Render(driver.get(), chunk.data(), 480);
				faded += 480;
			}
		}
		CHECK(faded > 9600 && faded < 48000 * 10);
		// Renders 0.2 seconds of the effect, sends command, then returns 0.4 seconds from 0.1 seconds
		// later: a cut sample leaves the DAC at its last byte, a step the output's DC filter removes
		auto tail = [&](uint8_t command, bool fade)
		{
			auto driver = create();
			if (fade)
			{
				// A fade started with the music, ending 0.1 to 0.11 seconds into the effect
				Cube_Command(driver.get(), 1, 0);
				Cube_Command(driver.get(), CUBE_FADE_OUT, 0);
				std::vector<int16_t> lead(2 * (faded - 4800));
				Cube_Render(driver.get(), lead.data(), faded - 4800);
			}
			std::vector<int16_t> pcm(2 * 9600);
			Cube_Command(driver.get(), 0x41, 0);
			Cube_Render(driver.get(), pcm.data(), 9600);
			if (command) Cube_Command(driver.get(), command, 0);
			Cube_Render(driver.get(), pcm.data(), 4800);
			pcm.resize(2 * 19200);
			Cube_Render(driver.get(), pcm.data(), 19200);
			return pcm;
		};
		CHECK(Audible(tail(0, false)));
		CHECK(!Audible(tail(CUBE_STOP, false)));
		CHECK(!Audible(tail(1, false)));
		CHECK(Audible(tail(0, true)));
	}
	return 0;
}
