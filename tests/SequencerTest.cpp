#include <cube_audio_driver/Driver.h>

#include <algorithm>
#include <array>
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
	CHECK(Cube_Command(d, CUBE_MUTE, 0) == CUBE_OK && !Cube_IsPlaying(d));
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && !Audible(split));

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
	constexpr int frames = (8LL * 48000 * 7 * 2304 * 67 + 53693174) / 53693175;
	CHECK(Cube_Render(d, split.data(), frames) == CUBE_OK && Cube_IsPlaying(d));
	CHECK(Cube_Render(d, split.data(), 1) == CUBE_OK && !Cube_IsPlaying(d));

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
	// muted channel decays towards silence through the DC filter instead).
	const std::string blip = R"(type: 1
tempo: 150
channels:
  psg1:
    - {cmd: volume, envelope: 0, volume: 14}
    - {note: A4, length: 40}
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
	CHECK(Cube_Command(d, 65, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && Audible(split));
	CHECK(!Cube_IsPlaying(d));
	for (int i = 1; i < 96000; i += 2) CHECK(split[i] == 0);
	CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
	CHECK(Cube_Command(d, 65, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && Cube_IsPlaying(d));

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
	CHECK(Cube_Render(d, split.data(), 1) == CUBE_OK && !Cube_IsPlaying(d));
	CHECK(Cube_LoadDirectory(d, argv[2]) == CUBE_OK);
	CHECK(Cube_Command(d, 1, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && Audible(split));
	CHECK(Cube_LoadDirectory(d, "missing-directory") == CUBE_INVALID_BANK);
	CHECK(Cube_IsPlaying(d));
	CHECK(Cube_Command(d, 2, 0) == CUBE_INVALID_TRACK);
	CHECK(Cube_Command(d, 65, 0) == CUBE_OK);
	CHECK(Cube_Render(d, split.data(), 48000) == CUBE_OK && Cube_IsPlaying(d));
	return 0;
}
