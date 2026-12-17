#ifndef CUBE_SEQUENCER_H
#define CUBE_SEQUENCER_H

#include "Sequence.h"
#include "SoundChips.h"

namespace Cube {

class Sequencer
{
public:
	explicit Sequencer(uint32_t rate) : chips(rate), m_rate(rate) {}

	SoundChips chips;
	void LoadDirectory(const char* directory);
	void Load(uint8_t id, Track track);
	void Load(Instruments bank);
	void Load(Samples samples);
	CubeResult Command(uint8_t command, uint8_t parameter);
	void Render(int16_t* output, size_t frames);
	bool Playing() const;
	bool UsesSamples(uint8_t id) const;
	bool GetChannelEvent(int channel, int offset, ChannelEvent& event) const;
	void SetFadeIn(uint8_t value) { m_fade_in = value; }

private:
	struct Channel
	{
		const Stream* stream = nullptr;
		size_t pc = 0, current = 0, a = 0, b = 0, loop = 0, effect_step = 0, env_step = 0;
		int remaining = 0, duration = 1, repeats = 0;
		int volume = 15, instrument = 0, envelope = 0, pan = 0xC0;
		int key_off = 0, transpose = 0, detune = 0, vibrato = 0, delay = 0;
		int frequency = 0, target = 0, speed = 0;
		bool once_a = false, once_b = false, keyed = false, sounding = false;
		const Sample* sample = nullptr;
		size_t cursor = 0;
		int64_t sample_time = 0;
	};

	void Stop();
	void Tick();
	void Step(Channel& channel, int index, bool audible);
	void Note(Channel& channel, int index, int pitch, bool audible);
	void Release(Channel& channel, int index, bool audible);
	void UpdatePitch(Channel& channel, int index);
	void WritePatch(const Channel& channel, int index);
	void WritePitch(const Channel& channel, int index);
	void WriteLevel(Channel& channel, int index);
	void Refresh();
	void SetTimer(int value);
	void RenderPCM(int16_t* output, size_t frames);

	const int64_t m_rate;
	std::array<std::unique_ptr<Track>, 256> m_tracks{};
	std::unique_ptr<Instruments> m_bank;
	Samples m_samples{};
	std::array<Channel, 10> m_channels{};
	std::array<Channel, 3> m_overlay{};
	int64_t m_tick_time = 0, m_period = 0;
	int m_fade_in = 15, m_ramp = 0;
	int m_level = 15, m_autofade = 0, m_fade = 0, m_fade_timer = 0;
	uint8_t m_pending = 0;
};

}
#endif
