#include "Sequence.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <charconv>
#include <stdexcept>
#include <string>

namespace Cube {

namespace
{
	void Require(bool valid)
	{
		if (!valid)
		{
			throw std::invalid_argument("Invalid Cube audio data");
		}
	}

	int Byte(const YAML::Node& node, const char* key, int fallback = 0)
	{
		return node[key] ? node[key].as<uint8_t>() : fallback;
	}

	int Pitch(const std::string& name)
	{
		constexpr std::array<std::string_view, 12> notes = {
			"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
		};
		Require(name.size() >= 2 && name.back() >= '0' && name.back() <= '9');
		const auto it = std::find(notes.begin(), notes.end(), name.substr(0, name.size() - 1));
		const int pitch = 12 * (name.back() - '0') + int(it - notes.begin());
		Require(it != notes.end() && pitch <= 0x6F);
		return pitch;
	}

	Event ReadEvent(const YAML::Node& node, int channel)
	{
		Require(node.IsMap());
		const int length = Byte(node, "length", -1);
		if (node["rest"]) return {Op::Rest, 0, length};
		if (node["note"]) return {Op::Note, Pitch(node["note"].as<std::string>()), length};
		if (node["sample"])
		{
			const int id = Byte(node, "sample");
			Require(channel == 5 && id > 0 && id <= 112);
			return {Op::Note, id - 1, length};
		}
		if (node["noise"])
		{
			Require(channel == 9);
			return {Op::Note, Byte(node, "noise") & 7, length};
		}
		const auto cmd = node["cmd"].as<std::string>();
		if (cmd == "instrument") return {Op::Instrument, Byte(node, "id")};
		if (cmd == "volume") return {Op::Volume, (Byte(node, "volume") & 15) | ((Byte(node, "envelope") & 15) << 4)};
		if (cmd == "vibrato") return {Op::Vibrato, Byte(node, "id")};
		if (cmd == "transpose") return {Op::Transpose, Byte(node, "raw")};
		if (cmd == "pan")
		{
			if (channel >= 6) return {Op::Pan, Byte(node, "tempo")};
			return {Op::Pan, (node["left"].as<bool>(false) ? 128 : 0) | (node["right"].as<bool>(false) ? 64 : 0)};
		}
		if (cmd == "key_off")
		{
			if (node["portamento_off"].as<bool>(false)) return {Op::Slide};
			if (node["portamento_speed"]) return {Op::Slide, std::clamp(Byte(node, "portamento_speed"), 1, 126)};
			return {Op::KeyOff, (Byte(node, "release") & 127) | (node["hold"].as<bool>(false) ? 128 : 0)};
		}
		if (cmd == "set_marker_a") return {Op::MarkerA};
		if (cmd == "set_marker_b") return {Op::MarkerB};
		if (cmd == "play_once_a") return {Op::OnceA};
		if (cmd == "play_once_b") return {Op::OnceB};
		if (cmd == "marker") return {Op::Marker};
		if (cmd == "jump_to_marker_a") return {Op::JumpA};
		if (cmd == "jump_to_marker_b") return {Op::JumpB};
		if (cmd == "begin_loop") return {Op::Begin, std::clamp(Byte(node, "count", 1), 1, 32)};
		if (cmd == "end_loop") return {Op::Repeat};
		if (cmd == "chain") return {Op::Chain, Byte(node, "operation", 1)};
		if (cmd == "end") return {Op::End};
		throw std::invalid_argument("Unknown or address-based command");
	}

	Stream ReadStream(const YAML::Node& nodes, int channel)
	{
		Require(nodes.IsSequence());
		Stream stream;
		stream.reserve(nodes.size() + 1);
		for (const auto& node : nodes)
		{
			stream.push_back(ReadEvent(node, channel));
		}
		stream.push_back({Op::End});
		// Resolve the two conditional skips once, outside the audio callback.
		size_t end_a = stream.size() - 1, end_b = end_a;
		for (size_t i = stream.size(); i-- > 0;)
		{
			auto& event = stream[i];
			switch (event.op)
			{
			case Op::End:
			case Op::Chain: end_a = end_b = i; break;
			case Op::Marker: end_b = i; break;
			case Op::OnceB: event.target = end_b; end_a = i; break;
			case Op::OnceA: event.target = end_a; break;
			default: break;
			}
		}
		return stream;
	}

	int Index(const YAML::Node& key, std::string_view prefix, int limit, int base = 10)
	{
		const auto name = key.as<std::string>();
		Require(name.starts_with(prefix));
		int index = 0;
		const auto end = name.data() + name.size();
		const auto result = std::from_chars(name.data() + prefix.size(), end, index, base);
		Require(result.ec == std::errc{} && result.ptr == end && index >= 0 && index < limit);
		return index;
	}

	std::vector<int> Table(const YAML::Node& node, int maximum)
	{
		auto values = node.as<std::vector<int>>();
		Require(!values.empty());
		for (int value : values) Require(value >= 0 && value <= maximum);
		return values;
	}
}

Track ReadTrack(std::string_view text, std::optional<bool> expected_sfx)
{
	const auto root = YAML::Load(std::string(text));
	const auto channels = root["channels"];
	Require(channels.IsMap());
	Track track;
	const bool sfx = expected_sfx.value_or(root["type"].IsDefined());
	Require(sfx || !root["type"].IsDefined());
	track.type = sfx ? Byte(root, "type", 2) : 0;
	Require(!sfx || track.type == 1 || track.type == 2);
	track.info.tempo = Byte(root, "tempo", 200);
	track.info.autofade_frames = root["autofade"] ? root["autofade"].as<uint16_t>() : 0;
	constexpr std::array keys = {"fm1", "fm2", "fm3", "fm4", "fm5", "dac", "psg1", "psg2", "psg3", "psg_noise"};
	for (int i = 0; i < 10; ++i)
	{
		if (track.type == 2 && (i < 3 || i > 5)) continue;
		const auto nodes = channels[track.type == 2 && i == 5 ? "fm6" : keys[i]];
		if (!nodes) continue;
		track.channels[i] = ReadStream(nodes, i);
		++track.info.channels;
	}
	Require(track.info.channels == channels.size());
	return track;
}

Instruments ReadInstruments(std::string_view patches, std::string_view parameters)
{
	Instruments bank;
	const auto instruments = YAML::Load(std::string(patches))["ym_instruments"];
	Require(instruments.IsMap() && instruments.size() != 0);
	for (const auto& entry : instruments)
	{
		auto& patch = bank.patches[Index(entry.first, "YM_INSTMT_", 256, 16)];
		patch.algorithm = entry.second["feedback_algo"].as<uint8_t>();
		const auto operators = entry.second["operators"];
		constexpr std::array slots = {"op1", "op3", "op2", "op4"};
		constexpr std::array fields = {"det_mult", "total_level", "ks_ar", "am_dr", "sr", "sl_rr", "ssg_eg"};
		for (int slot = 0; slot < 4; ++slot)
		{
			for (int field = 0; field < 7; ++field)
			{
				patch.data[field * 4 + slot] = operators[slots[slot]][fields[field]].as<uint8_t>();
			}
			Require(patch.data[4 + slot] < 128);
		}
		patch.present = true;
	}
	const auto root = YAML::Load(std::string(parameters));
	const auto params = root["instrument_params"];
	bank.levels = Table(params["ym_levels"], 127);
	bank.carriers = Table(params["slots_per_algo"], 15);
	bank.fm = Table(params["ym_frequencies"], 0x3FFF);
	bank.psg = Table(params["psg_frequencies"], 1023);
	Require(bank.levels.size() == 16 && bank.carriers.size() == 8);
	for (const auto& entry : params["pitch_effects"])
	{
		const int id = Index(entry.first, "t_PITCH_EFFECT_", 16);
		for (const auto& step : entry.second)
		{
			if (step.Scalar() == "loop" || step.Scalar() == "end")
			{
				bank.loop[id] = step.Scalar() == "loop";
				break;
			}
			bank.effects[id].push_back(step.as<int8_t>());
		}
	}
	for (int id = 0; id < 16; ++id)
	{
		bank.effect_bytes.start[id] = bank.effect_bytes.bytes.size();
		for (int step : bank.effects[id]) bank.effect_bytes.bytes.push_back(uint8_t(step));
		bank.effect_bytes.bytes.push_back(bank.loop[id] ? 0x80 : 0x81);
	}
	std::array<std::vector<uint8_t>, 16> raws;
	for (const auto& entry : root["psg_instruments"])
	{
		const int id = Index(entry.first, "t_PSG_INSTRUMENT_", 16);
		auto& env = bank.envelopes[id];
		auto& raw = raws[id];
		if (entry.second["raw"])
		{
			bool release = false, done = false;
			for (int value : Table(entry.second["raw"], 255))
			{
				raw.push_back(uint8_t(value));
				if (done) continue;
				(release ? env.release : env.attack).push_back(value & 15);
				if (release && (value & 128)) done = true;
				if (value & 128) release = true;
			}
		}
		else
		{
			env.attack = Table(entry.second["attack"], 15);
			env.release = Table(entry.second["release"], 15);
			for (const auto* part : {&env.attack, &env.release})
			{
				for (size_t i = 0; i < part->size(); ++i)
				{
					raw.push_back(uint8_t((*part)[i] | (i + 1 == part->size() ? 128 : 0)));
				}
			}
		}
	}
	// The envelopes lie one after the other, in order.
	for (int id = 0; id < 16; ++id)
	{
		bank.envelope_bytes.start[id] = bank.envelope_bytes.bytes.size();
		bank.envelope_bytes.bytes.insert(bank.envelope_bytes.bytes.end(), raws[id].begin(), raws[id].end());
	}
	return bank;
}

Samples ReadSamples(std::string_view text, std::string_view bank0, std::string_view bank1)
{
	Samples samples;
	const auto entries = YAML::Load(std::string(text))["samples"];
	Require(entries.IsSequence());
	for (const auto& entry : entries)
	{
		const int id = entry["id"].as<uint8_t>();
		const int bank = entry["bank"].as<uint8_t>();
		Require(id > 0 && bank <= 1);
		const auto bytes = bank ? bank1 : bank0;
		const auto start = entry["start_addr"].as<uint16_t>();
		const auto size = entry["length"].as<uint16_t>();
		Require(size && size_t(start) + size <= bytes.size());
		const int delay = entry["delay"].as<uint8_t>();
		// Approximate the Z80 main loop with no YM busy stalls, including DJNZ.
		samples[id].cycles = 201 + 13 * (delay ? delay : 256);
		samples[id].data.assign(bytes.data() + start, bytes.data() + start + size);
	}
	return samples;
}

}
