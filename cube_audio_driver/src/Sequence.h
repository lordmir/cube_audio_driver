#ifndef _CUBE_SEQUENCE_H_
#define _CUBE_SEQUENCE_H_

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

// Sixteen tables of bytes laid out one after the other, as the Z80 driver reads them: the pitch
// effects (t_PITCH_EFFECT_0-15, each step a signed frequency change, ended by 80h to start again or
// 81h to stay) and the PSG envelopes (t_PSG_INSTRUMENT_0-15, each step an amplitude, bit 7 marking
// the step the envelope holds at), instrument_params.asm. A channel keeps its step when its table
// changes, so a step can run past its own table into the next.
struct ByteTables
{
	std::vector<uint8_t> bytes;
	std::array<size_t, 16> start{};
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
	ByteTables effect_bytes, envelope_bytes;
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
#endif // _CUBE_SEQUENCE_H_
