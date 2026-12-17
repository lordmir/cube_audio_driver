#ifndef CUBE_SEQUENCE_H
#define CUBE_SEQUENCE_H

#include <cube_audio_driver/Driver.h>
#include <array>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace Cube {

enum class Op
{
	Note, Rest, Instrument, Volume, KeyOff, Slide, Vibrato, Pan, Transpose,
	MarkerA, MarkerB, OnceA, OnceB, Marker, JumpA, JumpB, Begin, Repeat, End, Chain
};

struct Event
{
	Op op;
	int value = 0;
	int length = -1;
	size_t target = 0;
};

using Stream = std::vector<Event>;

struct ChannelEvent
{
	int op = 0;
	int value = 0;
	int length = -1;
	size_t index = 0;
};

struct Track
{
	CubeTrackInfo info{};
	int type = 0;
	std::array<Stream, 10> channels;
};

struct Envelope
{
	std::vector<int> attack, release;
};

struct Patch
{
	std::array<uint8_t, 28> data{};
	uint8_t algorithm = 0;
	bool present = false;
};

struct Instruments
{
	std::array<Patch, 256> patches{};
	std::array<Envelope, 16> envelopes;
	std::array<std::vector<int>, 16> effects;
	std::array<bool, 16> loop{};
	std::vector<int> levels, carriers, fm, psg;
};

struct Sample
{
	std::vector<uint8_t> data;
	int cycles = 0;
};
using Samples = std::array<Sample, 256>;

Track ReadTrack(std::string_view text, std::optional<bool> sfx);
Instruments ReadInstruments(std::string_view patches, std::string_view parameters);
Samples ReadSamples(std::string_view text, std::string_view bank0, std::string_view bank1);

}
#endif
