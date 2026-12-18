#include "Sequencer.h"

#include <yaml-cpp/yaml.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace Cube {

namespace
{
	std::string ReadFile(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file) throw std::runtime_error("Bank file unavailable");
		return {std::istreambuf_iterator<char>(file), {}};
	}
}

void Sequencer::LoadDirectory(const char* directory)
{
	const std::filesystem::path dir(directory);
	const auto mapping = YAML::Load(ReadFile(dir / "bank_mapping.yaml"));
	const bool structured = is_directory(dir / "params");
	const auto params = structured ? dir / "params" : dir;
	auto bank = std::make_unique<Instruments>(ReadInstruments(
		ReadFile(params / "instruments.yaml"), ReadFile(params / "instrument_params.yaml")));
	Samples samples{};
	const auto first = params / "pcmbank0.bin";
	const auto second = params / "pcmbank1.bin";
	if (exists(first) || exists(second))
	{
		samples = ReadSamples(ReadFile(params / "samples.yaml"), ReadFile(first), ReadFile(second));
	}

	// Editors can export a subset of a bank. Missing slots stay unloaded.
	decltype(m_tracks) tracks{};
	bool loaded = false;
	for (bool sfx : {false, true})
	{
		const auto folder = structured ? dir / (sfx ? "sfx" : "music") : dir;
		const auto slots = mapping[sfx ? "sfx_slots" : "music_slots"];
		if (!slots) continue;
		if (!slots.IsMap()) throw std::invalid_argument("Expected a slot map");
		for (const auto& entry : slots)
		{
			const int id = entry.first.as<uint8_t>() + (sfx ? 0 : 1);
			const auto name = entry.second.as<std::string>();
			if (id < (sfx ? 0x41 : 1) || id > (sfx ? 0x7A : 0x40) ||
				name.empty() || name.find_first_of("/\\:") != std::string::npos)
			{
				throw std::invalid_argument("Invalid bank slot");
			}
			const auto path = folder / (name + ".yaml");
			if (!exists(path)) continue;
			tracks[id] = std::make_unique<Track>(ReadTrack(ReadFile(path), sfx));
			loaded = true;
		}
	}
	if (!loaded) throw std::invalid_argument("No mapped tracks");
	// Commit only after all available files have parsed successfully.
	Stop();
	m_tracks = std::move(tracks);
	m_bank = std::move(bank);
	m_samples = std::move(samples);
	Boot();
}

}
