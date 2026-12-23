#ifndef _CUBE_SEQUENCER_H_
#define _CUBE_SEQUENCER_H_

#include "Sequence.h"
#include "SoundChips.h"

namespace Cube {

class Sequencer
{
public:
	explicit Sequencer(uint32_t rate);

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
	// A channel's state block (YM_CHANNEL_DATA_1 and on, sounddrv.asm). Starting a track or effect
	// resets only part of it (Load_Music_Channels, InitChannelDataForSFX, :407-438, :548-564): the
	// rest, the volume, instrument, key-off point, last length, vibrato and loop state among it,
	// carries over from whatever played on the channel before. The defaults are the driver's
	// (channel_data.asm).
	struct Channel
	{
		const Stream* stream = nullptr;
		size_t pc = 0, current = 0, a = 0, b = 0, loop = 0, effect_step = 0, env_step = 0;
		int remaining = 0, duration = 24, repeats = 0;
		int volume = 14, instrument = 0, envelope = 0, pan = 0;
		int release = 1, transpose = 0, detune = 0, vibrato = 0, delay = 0;
		// The frequency (+0Eh), an FM slide's target (+11h, 0: none) and speed (+1Fh)
		int frequency = 0, slide = 0, speed = 0;
		// +08h: bit 7 holds the note past its key-off point; on the PSG bit 0 marks a rest and
		// bit 1 a released note
		uint8_t gate = 0;
		// PSG +1Eh: the next note restarts the envelope and the vibrato delay
		bool restart = true;
		bool once_a = false, once_b = false;
	};

	void Idle();
	void Boot();
	void Stop();
	void StopMusic();
	void FadeOut();
	void Resume();
	void ResumeTick();
	CubeResult Proceed(uint8_t command, uint8_t parameter, bool resumed);
	CubeResult Run(uint8_t command, uint8_t parameter, bool timed);
	void Update();
	void CheckOps();
	bool Tick();
	void Start(Channel& channel, const Stream& stream);
	void Step(Channel& channel, int index);
	void Note(Channel& channel, int index, int pitch);
	void Release(Channel& channel, int index);
	void End(Channel& channel, int index);
	void UpdatePitch(Channel& channel, int index);
	void UpdatePSG(Channel& channel, int index);
	int VibratoStep(Channel& channel);
	uint8_t EnvelopeByte(const Channel& channel) const;
	bool Writable(int index) const;
	void WriteFM(int index, uint8_t reg, uint8_t value);
	void KeyFM(int index, bool on);
	void LoadInstrument(Channel& channel, int index, int volume);
	void WritePitch(const Channel& channel, int index);
	void RequestSample(int sample);
	void LoadSample();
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
	int m_level = 15, m_autofade = 0, m_fade = 0, m_fade_timer = 0x63;
	bool m_fading = false;
	// CURRENTLY_MANAGING_SFX_TYPE_2: clear while the music's channels parse, set from then on
	bool m_sfx = false;
	// Mute_Sound waiting for the next command, and a tick falling due meanwhile
	bool m_muted = false, m_tick_due = false;
	// Timer B's overflow flag still set after a tick that ended a fade, as the command that ended a
	// mute runs between that tick and the next
	bool m_tick_after = false;
	// T-states the Z80 driver would spend before Main takes the command: the end of a mute
	int64_t m_busy = 0;
	// Instruments the tick loaded (for the time it takes)
	int m_loads = 0;
	// A command has run since the driver booted (or reloaded): track 20h no longer sets the tempo
	bool m_started = false;
	uint8_t m_pending = 0;
	// The DAC stream (hl and de in Main_Loop) and NEW_SAMPLE_TO_LOAD
	const Sample* m_dac = nullptr;
	size_t m_dac_cursor = 0;
	int64_t m_dac_time = 0;
	int m_new_sample = 0;
};

}
#endif // _CUBE_SEQUENCER_H_
