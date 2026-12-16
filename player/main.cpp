#include <cube_audio_driver/Driver.h>

#ifndef __EMSCRIPTEN__
#include "Tone.h"
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>

namespace
{
	constexpr int RATE = 48000;
	using Path = std::filesystem::path;

	Path ResolveFile(const Path& path)
	{
		if (path.has_parent_path() || exists(path)) return path;
		for (const auto* folder : {"music", "sfx"})
		{
			const auto candidate = Path("assets/audio") / folder / path;
			if (exists(candidate)) return candidate;
		}
		return path;
	}

	Path ParametersFor(const Path& file)
	{
		const auto dir = file.parent_path();
		if (exists(dir / "instruments.yaml")) return dir;
		const auto params = dir / ".." / "params";
		return is_directory(params) ? params : dir;
	}

	std::string Read(const Path& path)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file) throw std::runtime_error("Cannot open " + path.string());
		return {std::istreambuf_iterator<char>{file}, {}};
	}

	void LoadBanks(CubeDriver* driver, const Path& dir, bool needs_pcm)
	{
		const auto patches = Read(dir / "instruments.yaml");
		const auto params = Read(dir / "instrument_params.yaml");
		if (Cube_LoadInstruments(driver, patches.data(), patches.size(), params.data(), params.size()) != CUBE_OK)
		{
			throw std::runtime_error("Invalid instruments.yaml or instrument_params.yaml");
		}
		if (!needs_pcm) return;
		if (!exists(dir / "pcmbank0.bin") || !exists(dir / "pcmbank1.bin"))
		{
			std::cerr << "Missing pcmbank0.bin or pcmbank1.bin. Playing without DAC samples.\n";
			return;
		}
		const auto samples = Read(dir / "samples.yaml");
		const auto first = Read(dir / "pcmbank0.bin");
		const auto second = Read(dir / "pcmbank1.bin");
		if (Cube_LoadSamples(driver, samples.data(), samples.size(),
			reinterpret_cast<const uint8_t*>(first.data()), first.size(),
			reinterpret_cast<const uint8_t*>(second.data()), second.size()) != CUBE_OK)
		{
			throw std::runtime_error("Invalid samples.yaml or PCM bank");
		}
	}

	uint8_t LoadFile(CubeDriver* driver, const Path& path)
	{
		const auto yaml = Read(path);
		CubeTrackInfo info{};
		uint8_t type = 0;
		if (Cube_LoadStandalone(driver, yaml.data(), yaml.size(), &info, &type) != CUBE_OK)
		{
			throw std::runtime_error("Invalid music or SFX file " + path.string());
		}
		std::cout << path.string();
		if (type)
		{
			std::cout << " - SFX type " << int(type) << ", " << int(info.channels) << " channels";
		}
		else
		{
			std::cout << " - tempo " << int(info.tempo) << ", " << int(info.channels)
				<< " channels, autofade " << info.autofade_frames << " frames";
		}
		std::cout << std::endl;
		return type ? CUBE_PLAY_FIRST_SFX : CUBE_PLAY_FIRST_TRACK;
	}

	int Seconds(std::string_view arg)
	{
		int value = 0;
		const auto end = arg.data() + arg.size();
		const auto result = std::from_chars(arg.data(), end, value);
		if (result.ec != std::errc{} || result.ptr != end || value < 1 || value > 3600)
		{
			throw std::runtime_error("Duration must be 1 to 3600 seconds");
		}
		return value;
	}

	void RenderWave(CubeDriver* driver, const Path& path, int seconds)
	{
		if (path.extension() != ".wav") throw std::runtime_error("Expected a .wav output file");
		std::ofstream file(path, std::ios::binary);
		file.exceptions(std::ios::badbit | std::ios::failbit);
		auto write = [&](uint32_t value, int bytes)
		{
			for (int i = 0; i < bytes; ++i) file.put(static_cast<char>(value >> (8 * i)));
		};
		const int size = seconds * RATE * 4;
		file << "RIFF";
		write(size + 36, 4);
		file << "WAVEfmt ";
		write(16, 4);
		write(1, 2);
		write(2, 2);
		write(RATE, 4);
		write(RATE * 4, 4);
		write(4, 2);
		write(16, 2);
		file << "data";
		write(size, 4);
		std::array<int16_t, 2048> buffer;
		for (int remaining = seconds * RATE; remaining > 0;)
		{
			const int frames = std::min(remaining, int(buffer.size() / 2));
			Cube_Render(driver, buffer.data(), frames);
			for (int i = 0; i < frames * 2; ++i) write(static_cast<uint16_t>(buffer[i]), 2);
			remaining -= frames;
		}
		file.close();
	}
}

int main(int argc, char** argv)
try
{
	const std::string mode = argc > 1 ? argv[1] : "";
	const char* overlay = nullptr;
	if ((mode == "--play" || mode == "--render") && argc >= 5 && std::string_view(argv[argc - 2]) == "--sfx")
	{
		overlay = argv[argc - 1];
		argc -= 2;
	}
	bool valid = (mode == "--inspect" && argc == 3) || (mode == "--render" && argc == 5);
#ifndef __EMSCRIPTEN__
	if (mode == "--tone" && argc == 2) return PlayTone();
	valid |= mode == "--bank" && (argc == 4 || argc == 5);
	valid |= (mode == "--play" || mode == "--sfx") && (argc == 3 || argc == 4);
#endif
	if (!valid)
	{
		std::cerr << "Usage: cube_player --inspect FILE.yaml\n"
			<< "       cube_player --render FILE.yaml OUTPUT.wav SECONDS [--sfx EFFECT.yaml]\n";
#ifndef __EMSCRIPTEN__
		std::cerr << "       cube_player --tone\n"
			<< "       cube_player --play FILE.yaml [SECONDS] [--sfx EFFECT.yaml]\n"
			<< "       cube_player --sfx EFFECT.yaml [SECONDS]\n"
			<< "       cube_player --bank DIRECTORY HEX_COMMAND [SECONDS]\n";
#endif
		return 1;
	}
	const Path input(argv[2]);
	std::unique_ptr<CubeDriver, decltype(&Cube_Destroy)> driver(Cube_Create(RATE), Cube_Destroy);
	if (!driver) throw std::runtime_error("Cannot create driver");
#ifndef __EMSCRIPTEN__
	if (mode == "--bank")
	{
		std::string_view hex(argv[3]);
		if (hex.starts_with("0x")) hex.remove_prefix(2);
		unsigned id = 0;
		const auto end = hex.data() + hex.size();
		const auto result = std::from_chars(hex.data(), end, id, 16);
		if (result.ec != std::errc{} || result.ptr != end || !id || id > 0x7A)
		{
			throw std::runtime_error("Expected a hexadecimal command from 01 to 7A");
		}
		const auto root = !exists(input / "bank_mapping.yaml") && exists(input / "assets/audio/bank_mapping.yaml")
			? input / "assets/audio" : input;
		const auto params = is_directory(root / "params") ? root / "params" : root;
		if (Cube_LoadDirectory(driver.get(), root.string().c_str()) != CUBE_OK) throw std::runtime_error("Cannot load audio bank");
		if (Cube_Command(driver.get(), id, 0) != CUBE_OK) throw std::runtime_error("Command slot unavailable");
		if (Cube_UsesSamples(driver.get(), id) && !exists(params / "pcmbank0.bin"))
		{
			std::cerr << "Playing without DAC samples.\n";
		}
		return PlayTrack(driver.get(), argc == 5 ? Seconds(argv[4]) : 0);
	}
#endif
	const auto path = ResolveFile(input);
	const uint8_t command = LoadFile(driver.get(), path);
	if (mode == "--inspect") return 0;
	if (mode == "--sfx" && command != CUBE_PLAY_FIRST_SFX)
	{
		throw std::runtime_error("Expected an SFX file with type 1 or 2");
	}
	if (overlay && (command != CUBE_PLAY_FIRST_TRACK || LoadFile(driver.get(), ResolveFile(overlay)) != CUBE_PLAY_FIRST_SFX))
	{
		throw std::runtime_error("An overlay requires a music file followed by --sfx EFFECT.yaml");
	}
	LoadBanks(driver.get(), ParametersFor(path), Cube_UsesSamples(driver.get(), command) ||
		(overlay && Cube_UsesSamples(driver.get(), CUBE_PLAY_FIRST_SFX)));
	if (Cube_Command(driver.get(), command, 0) != CUBE_OK ||
		(overlay && Cube_Command(driver.get(), CUBE_PLAY_FIRST_SFX, 0) != CUBE_OK))
	{
		throw std::runtime_error("Cannot start playback");
	}
#ifndef __EMSCRIPTEN__
	if (mode == "--play" || mode == "--sfx") return PlayTrack(driver.get(), argc == 4 ? Seconds(argv[3]) : 0);
#endif
	RenderWave(driver.get(), argv[3], Seconds(argv[4]));
	return 0;
}
catch (const std::exception& error)
{
	std::cerr << error.what() << '\n';
	return 1;
}
