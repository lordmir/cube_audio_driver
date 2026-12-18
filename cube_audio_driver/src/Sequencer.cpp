#include "Sequencer.h"

#include <algorithm>
#include <utility>

// References are to Landstalker's Z80 sound driver, code/audio/sounddrv.asm in the disassembly.
namespace Cube {

namespace
{
	constexpr int64_t MASTER = 53693175;
	// FadeOut's step length (FADE_OUT_LENGTH, :2897-2904), and FADE_OUT_TIMER's value while no fade
	// runs (:401-402, :638-641)
	constexpr int FADE_LENGTH = 0x12, NO_FADE = 0x63;
	// The value of NEW_SAMPLE_TO_LOAD that stops the DAC (LoadDacSound, :274-279)
	constexpr int STOP_SAMPLE = 0xFE;
	// The driver's boot command (init: ld a,20h / call Main, :16-17), and the tempo a track has
	// without one
	constexpr uint8_t BOOT_TRACK = 0x20;
	constexpr int DEFAULT_TEMPO = 200;
	// Load_Music's timing in Z80 T-states after Main takes the command, measured on the game's
	// driver: StopMusic reloads FM1-FM5's instruments, then 26h (the new tempo) is written, about
	// 6,900 sooner for each of FM4 and FM5 that a type 2 effect plays on, and 27h=3Ah after the
	// channels are set up.
	constexpr int64_t TEMPO_WRITE = 33350, SKIPPED_INSTRUMENT = 6900, TIMER_LOAD = 5150;
	// The end of a mute, from the command to the tick that fell due clearing Timer B's flag (its
	// YM_LoadTimerB, 400 T-states in): Update_YM_InstrumentsLevels reloads FM1-FM5, and FM4's and
	// FM5's under a type 2 effect, about 7,000 T-states more each. Then that tick runs: 3,500 and
	// about 700 for each channel that plays (it varies with the music), and 6,500 for each
	// instrument it loads.
	constexpr int64_t RESUME_RELOAD = 35950, EFFECT_INSTRUMENT = 7000, TICK_TIME = 3500, CHANNEL_TIME = 700,
		LOAD_TIME = 6500;

	uint8_t Key(int index)
	{
		return index < 3 ? index : index + 1;
	}

	int VibratoDelay(int vibrato)
	{
		return std::max(0, (vibrato & 15) * 2 - 1);
	}
}

Sequencer::Sequencer(uint32_t rate) : chips(rate), m_rate(rate)
{
	// The DAC channels' key-off point starts at 0 (channel_data.asm). The driver's boot command
	// (init: ld a,20h / call Main) runs StopMusic, which leaves FM1-FM5 at volume 0, and centres FM4
	// and FM5 for the music (Load_Music, :449-451).
	m_channels[5].release = m_overlay[2].release = 0;
	for (int i = 0; i < 5; ++i) m_channels[i].volume = 0;
	m_channels[3].pan = m_channels[4].pan = 0xC0;
	Idle();
	Boot();
}

bool Sequencer::UsesSamples(uint8_t id) const
{
	if (!m_tracks[id]) return false;
	const auto& stream = m_tracks[id]->channels[5];
	return std::any_of(stream.begin(), stream.end(), [](const Event& e) { return e.op == Op::Note; });
}

void Sequencer::Load(uint8_t id, Track track)
{
	auto next = std::make_unique<Track>(std::move(track));
	// Channel cursors point into the installed streams. Retire them before replacement.
	if (m_tracks[id])
	{
		for (const auto& stream : m_tracks[id]->channels)
		{
			for (const auto& ch : m_channels) if (ch.stream == &stream) Stop();
			for (const auto& ch : m_overlay) if (ch.stream == &stream) Stop();
		}
	}
	m_tracks[id] = std::move(next);
	if (id == BOOT_TRACK && !m_started) Boot();
}

void Sequencer::Load(Instruments bank)
{
	auto next = std::make_unique<Instruments>(std::move(bank));
	if (Playing()) Stop();
	m_bank = std::move(next);
}

void Sequencer::Load(Samples samples)
{
	if (Playing()) Stop();
	m_samples = std::move(samples);
}

// The chips as the Z80 driver leaves them between tracks: every FM channel centred and the DAC on
// (Load_Music, :390-391, :442-454; nothing turns either off again).
void Sequencer::Idle()
{
	chips.Reset();
	for (int i = 0; i < 6; ++i) chips.WriteYM2612(i / 3, 0xB4 + i % 3, 0xC0);
	chips.WriteYM2612(0, 0x2B, 0x80);
}

// The boot command starts track 20h (silent in the game): Timer B runs at its tempo from then on,
// before any command, ticking with nothing to play (a fade-out or an autofade runs on), and an
// effect played before any music keeps that tempo. The boot track itself isn't played. The clock's
// phase is arbitrary: here it overflows as rendering starts.
void Sequencer::Boot()
{
	const auto& track = m_tracks[BOOT_TRACK];
	SetTimer((track ? track->info.tempo : DEFAULT_TEMPO) + 3);
	m_tick_time = 0;
}

// Retires everything that plays and resets the chips, for new data (Load), and boots the driver
// again. The channels keep their state for the next track, as in the Z80 driver. Nothing else stops
// the driver: like the Z80's, it ticks on with nothing left to play (the fade-in, an autofade and a
// fade-out run on) and leaves the chips as the last track or effect did.
void Sequencer::Stop()
{
	for (auto& ch : m_channels) ch.stream = nullptr;
	for (auto& ch : m_overlay) ch.stream = nullptr;
	m_pending = 0;
	m_autofade = m_fade = 0;
	m_fading = false;
	m_fade_timer = NO_FADE;
	m_muted = m_tick_due = m_tick_after = m_started = false;
	m_dac = nullptr;
	m_new_sample = 0;
	Idle();
	Boot();
}

// StopMusic (:568-644): command FEh, the end of a fade and the start of a track. FM1-FM5 get their
// instrument at volume 0 and a key-off, but for FM4 and FM5 while a type 2 effect plays on them
// (:594-612); the PSG is silenced and the music's channels end. The effect plays on, and so does the
// DAC sample in progress here (the command's own cut is in Command).
void Sequencer::StopMusic()
{
	for (int i = 0; i < 5; ++i)
	{
		if (i >= 3 && m_overlay[i - 3].stream) continue;
		LoadInstrument(m_channels[i], i, 0);
		chips.WriteYM2612(0, 0x28, Key(i));
	}
	for (int i = 0; i < 4; ++i) chips.WritePSG(0x9F | (i << 5));
	for (auto& ch : m_channels) ch.stream = nullptr;
	m_fading = false;
	m_fade = 0;
	m_fade_timer = NO_FADE;
}

void Sequencer::FadeOut()
{
	m_fading = true;
	m_fade_timer = FADE_LENGTH;
}

// The end of a mute (Mute_WaitForOp, :110-124): any command byte reloads the FM instruments at
// their volume and returns to Main_Loop (dropping Main's return to Main_CheckOps).
void Sequencer::Resume()
{
	m_muted = false;
	Refresh();
}

// Main_Loop then runs the tick that fell due meanwhile, if one did, before the command (:23-28,
// :37-40). An overflow while the instruments reloaded found the flag still set, and goes with it.
// A tick that ends a fade leaves Timer B's flag set: the next runs after the command. A track's
// chained command, posted by that tick, replaces the command in NEW_OPERATION.
void Sequencer::ResumeTick()
{
	if (!std::exchange(m_tick_due, false)) return;
	const int64_t effects = (m_overlay[0].stream != nullptr) + (m_overlay[1].stream != nullptr);
	auto lose = [&](int64_t until) {
		while (m_tick_time > 0 && m_tick_time < until * 15 * m_rate) m_tick_time += m_period;
	};
	m_busy = RESUME_RELOAD + effects * EFFECT_INSTRUMENT;
	lose(m_busy);
	auto active = [](const Channel& ch) { return ch.stream != nullptr; };
	const int64_t playing = std::count_if(m_channels.begin(), m_channels.end(), active) +
		std::count_if(m_overlay.begin(), m_overlay.end(), active);
	const bool parsed = Tick();
	m_busy += (parsed ? TICK_TIME + playing * CHANNEL_TIME : 0) + m_loads * LOAD_TIME;
	if (parsed) return;
	// The flag stays set through the fade's end, and the command, until the next tick or a track
	// start clears it.
	m_tick_after = true;
	lose(m_busy);
}

bool Sequencer::Playing() const
{
	auto active = [](const Channel& ch) { return ch.stream != nullptr; };
	return std::any_of(m_channels.begin(), m_channels.end(), active) ||
		std::any_of(m_overlay.begin(), m_overlay.end(), active) || m_dac;
}

bool Sequencer::GetChannelEvent(int channel, int offset, ChannelEvent& event) const
{
	if (channel < 0 || channel >= 10) return false;
	const auto& ch = channel >= 3 && channel <= 5 && m_overlay[channel - 3].stream
		? m_overlay[channel - 3] : m_channels[channel];
	if (!ch.stream) return false;
	const auto index = static_cast<int64_t>(ch.current) + offset;
	if (index < 0 || static_cast<size_t>(index) >= ch.stream->size()) return false;
	const auto& source = (*ch.stream)[static_cast<size_t>(index)];
	event = {static_cast<int>(source.op), source.value, source.length, static_cast<size_t>(index)};
	return true;
}

void Sequencer::SetTimer(int value)
{
	// YM2612 Timer B divides its input clock by 144 * 16. Keep the fractional
	// frame remainder in master-clock units across ticks and render calls.
	m_period = m_rate * 7 * 144 * 16 * (256 - (value & 255));
}

// A command from the host. Main_CheckOps (:37-47) runs it (Main), then LoadDacSound: a sample a tick
// asked for starts after the command, a stop's included.
CubeResult Sequencer::Command(uint8_t command, uint8_t parameter)
{
	if (!command) return CUBE_INVALID_ARGUMENT;
	m_started = true;
	m_busy = 0;
	const bool resumed = m_muted;
	if (resumed)
	{
		Resume();
		ResumeTick();
	}
	return Proceed(command, parameter, resumed);
}

CubeResult Sequencer::Proceed(uint8_t command, uint8_t parameter, bool resumed)
{
	auto result = CUBE_OK;
	// A second FFh only ends the mute (Mute_WaitForOp clears NEW_OPERATION, :114-117).
	if (m_pending) Run(std::exchange(m_pending, uint8_t(0)), 0, true);
	else if (!resumed || command != CUBE_MUTE) result = Run(command, parameter, true);
	if (!m_muted)
	{
		LoadSample();
		if (std::exchange(m_tick_after, false)) Update();
	}
	return result;
}

// Main (:314-349). A command this driver rejects still ends a mute (above), as any command byte
// does in the Z80 driver. A command runs m_busy T-states after the call to Command, or (timed
// false) right after a tick, which posted it.
CubeResult Sequencer::Run(uint8_t command, uint8_t parameter, bool timed)
{
	switch (command)
	{
	case CUBE_SET_LEVEL:
		// Update_YM_Level (:183-190)
		m_level = parameter & 15;
		Refresh();
		return CUBE_OK;
	case CUBE_STOP:
		StopMusic();
		// StopMusic returns to Main_CheckOps with de, the DAC byte count, at 0 (:634, :37-47): the
		// command stops the DAC sample in progress, an effect's too. A sample a tick asked for and
		// LoadDacSound hasn't started yet still starts. A fade's end and a track's start keep de
		// (UpdateSound, Main, :648-651, :330-331).
		m_dac = nullptr;
		return CUBE_OK;
	case CUBE_MUTE:
		// Mute_Sound (:66-108): every FM operator's total level at 7Fh, an effect's included, the PSG
		// silenced, then nothing (no tick, no DAC byte, no sample started) until the next command.
		m_sfx = false;
		for (int part = 0; part < 2; ++part)
		{
			for (int reg = 0x40; reg < 0x50; ++reg)
			{
				if ((reg & 3) != 3) chips.WriteYM2612(part, reg, 0x7F);
			}
		}
		for (int i = 0; i < 4; ++i) chips.WritePSG(0x9F | (i << 5));
		m_muted = true;
		m_tick_due = false;
		return CUBE_OK;
	case CUBE_FADE_OUT:
		FadeOut();
		return CUBE_OK;
	default: break;
	}
	if (command > 0x7A) return CUBE_UNSUPPORTED;
	if (!m_tracks[command]) return CUBE_INVALID_TRACK;
	if (!m_bank) return CUBE_MISSING_BANK;
	const auto& track = *m_tracks[command];
	if (track.type == 0)
	{
		// Load_Music (:364-465)
		m_level = m_fade_in & 15;
		m_ramp = 0;
		const int skipped = (m_overlay[0].stream != nullptr) + (m_overlay[1].stream != nullptr);
		StopMusic();
		m_autofade = track.info.autofade_frames;
		chips.WriteYM2612(0, 0x2B, 0x80);
		const int64_t before = m_period;
		SetTimer(track.info.tempo + 3);
		if (timed)
		{
			// A Timer B overflow while Load_Music runs has its tick dropped: the 27h=3Ah write at the
			// end clears the flag (YM_LoadTimerB, :460). The counter reloaded with 26h as it was then.
			// A start chained after a tick runs long before the next overflow.
			const int64_t unit = 15 * m_rate;
			const int64_t tempo_at = (m_busy + TEMPO_WRITE - skipped * SKIPPED_INSTRUMENT) * unit;
			const int64_t cleared_at = tempo_at + TIMER_LOAD * unit;
			while (m_tick_time > 0 && m_tick_time < cleared_at)
			{
				m_tick_time += m_tick_time < tempo_at ? before : m_period;
			}
			// and with the flag goes a tick still due after a fade's end
			m_tick_after = false;
		}
		for (int i = 0; i < 10; ++i) Start(m_channels[i], track.channels[i]);
		// Activate_Stereo_Outputs: YM_Input goes through YM2_ConditionalInput, which writes as
		// CURRENTLY_MANAGING_SFX_TYPE_2 is set from the last tick: an effect's channels are centred too.
		for (int i = 0; i < 6; ++i) chips.WriteYM2612(i / 3, 0xB4 + i % 3, 0xC0);
		m_channels[3].pan = m_channels[4].pan = 0xC0;
		// The DAC sample in progress stops, an effect's too (:458-459)
		m_new_sample = STOP_SAMPLE;
	}
	else
	{
		// An effect keeps the running tempo (Load_SFX writes no timer, :470-544).
		for (int i = 0; i < 10; ++i)
		{
			const auto& stream = track.channels[i];
			if (stream.empty() || stream.front().op == Op::End) continue;
			if (track.type == 1)
			{
				// Load_SFX_Channels (:487-504) writes nothing to the chips.
				Start(m_channels[i], stream);
				continue;
			}
			// Load_SFX_Type_2 (:509-544) keys each of its channels off and centres it. The DAC sample in
			// progress plays on until the effect's first.
			Start(m_overlay[i - 3], stream);
			chips.WriteYM2612(0, 0x28, Key(i));
			chips.WriteYM2612(1, 0xB4 + i - 3, 0xC0);
		}
	}
	return CUBE_OK;
}

// Load_Music_Channels and InitChannelDataForSFX (:407-438, :548-564) reset only the cursor, the
// event countdown, the gate bits (+08h), marker A, the transpose, detune and slide speed, and set
// +1Eh to 1 (the PSG's next note restarts its envelope). The frequency, an FM slide's target, the
// vibrato and envelope steps carry over. A stream starting with FFh leaves the channel ended.
void Sequencer::Start(Channel& ch, const Stream& stream)
{
	ch.stream = stream.empty() || stream.front().op == Op::End ? nullptr : &stream;
	ch.pc = ch.current = ch.a = 0;
	ch.remaining = 0;
	ch.gate = 0;
	ch.transpose = ch.detune = ch.speed = 0;
	ch.pan = 1;
	ch.restart = true;
}

// YM2_ConditionalInput and YM1_ConditionalInput (:756-815): while the music's channels parse
// (CURRENTLY_MANAGING_SFX_TYPE_2 clear), their writes to FM4-FM6 are dropped while a type 2 effect
// plays on the channel.
bool Sequencer::Writable(int index) const
{
	return index < 3 || index > 5 || m_sfx || !m_overlay[index - 3].stream;
}

void Sequencer::WriteFM(int index, uint8_t reg, uint8_t value)
{
	if (Writable(index)) chips.WriteYM2612(index / 3, reg + index % 3, value);
}

void Sequencer::KeyFM(int index, bool on)
{
	if (Writable(index)) chips.WriteYM2612(0, 0x28, (on ? 0xF0 : 0) | Key(index));
}

// YM1_LoadInstrument and YM2_Load_Instrument (:1651-1771, :1778-1906) store the volume and write the
// instrument, its carriers' total level scaled by the music level and the fade, but for FM4 and FM5
// while CURRENTLY_MANAGING_SFX_TYPE_2 is set: then at the volume as it is (:1783-1788).
void Sequencer::LoadInstrument(Channel& ch, int index, int volume)
{
	ch.volume = volume;
	if (!m_bank || !Writable(index)) return;
	const auto& patch = m_bank->patches[ch.instrument];
	if (!patch.present) return;
	++m_loads;
	const int level = index >= 3 && m_sfx ? volume : std::clamp(m_level + volume - 15 - m_fade, 0, 15);
	const int carriers = m_bank->carriers[patch.algorithm & 7];
	for (int i = 0; i < 28; ++i)
	{
		int value = patch.data[i];
		// The Cube patch stores carrier loudness inverted relative to YM total level.
		if (i >= 4 && i < 8 && (carriers & (1 << (i - 4))))
		{
			value = std::min(127, 127 - value + m_bank->levels[level]);
		}
		chips.WriteYM2612(index / 3, 0x30 + i * 4 + index % 3, value);
	}
	chips.WriteYM2612(index / 3, 0xB0 + index % 3, patch.algorithm);
}

// Update_YM_InstrumentsLevels (:128-178), for command F0h, a fade-in step and the end of a mute:
// FM1-FM5 reload their instrument at their volume, whether their stream plays or has ended, then a
// type 2 effect's FM4 and FM5 theirs. It runs with CURRENTLY_MANAGING_SFX_TYPE_2 as the last tick
// left it, set (but after a mute, :70), so the music's FM4 and FM5 get their volume unscaled, and
// over an effect's instrument, which follows.
void Sequencer::Refresh()
{
	if (!m_bank) return;
	for (int i = 0; i < 5; ++i) LoadInstrument(m_channels[i], i, m_channels[i].volume);
	m_sfx = true;
	for (int i = 0; i < 2; ++i)
	{
		if (m_overlay[i].stream) LoadInstrument(m_overlay[i], i + 3, m_overlay[i].volume);
	}
}

void Sequencer::WritePitch(const Channel& ch, int index)
{
	if (index < 5)
	{
		WriteFM(index, 0xA4, uint8_t(ch.frequency >> 8));
		WriteFM(index, 0xA0, uint8_t(ch.frequency));
	}
	else
	{
		chips.WritePSG(uint8_t(0x80 | ((index - 6) << 5) | (ch.frequency & 15)));
		chips.WritePSG((ch.frequency >> 4) & 63);
	}
}

// DAC_SetNewSample (:829-855): the DAC channel of the music (or of a type 1 effect) only starts or
// stops a sample at full music level, before the third fade step, and while no type 2 effect plays
// on FM6. The last request of a tick wins.
void Sequencer::RequestSample(int sample)
{
	if (!m_sfx && (m_overlay[2].stream || m_fade >= 3 || m_level != 15)) return;
	m_new_sample = sample;
}

void Sequencer::LoadSample()
{
	const int sample = std::exchange(m_new_sample, 0);
	if (!sample) return;
	m_dac = sample != STOP_SAMPLE && !m_samples[sample].data.empty() ? &m_samples[sample] : nullptr;
	m_dac_cursor = 0;
	m_dac_time = 0;
}

// The key-off point of FM1-FM5 and the DAC (YM1_ParseData_Channel, :911-924;
// DAC_ParseData_Channel, :1918-1929). The PSG's is in UpdatePSG.
void Sequencer::Release(Channel& ch, int index)
{
	if (ch.gate || ch.remaining != ch.release) return;
	if (index < 5) KeyFM(index, false);
	else RequestSample(STOP_SAMPLE);
}

void Sequencer::Note(Channel& ch, int index, int pitch)
{
	if (index == 5)
	{
		RequestSample(pitch + 1);
		return;
	}
	if (index < 5)
	{
		// YM1_Parse_PlayNote and YM2_Parse_PlayNote (:1032-1080, :1442-1470): with a slide speed set
		// the note becomes the slide's target, otherwise the frequency. The note's frequency is
		// written, then the key-on; the instrument stays as the last volume command (or level change)
		// loaded it. FM4 and FM5 write it with YM1's register operands, which FM3 left at A6h/A2h:
		// to FM6's registers (part 2, the DAC's channel, unheard). They key on at the frequency they
		// had, and get the note's in the held-note part that follows.
		const int note = pitch + ch.transpose;
		int frequency = ch.frequency;
		if (note >= 0 && size_t(note) < m_bank->fm.size())
		{
			frequency = (m_bank->fm[note] + ch.detune * 2) & 0xFFFF;
			if (ch.speed) ch.slide = frequency;
			else
			{
				ch.frequency = frequency;
				ch.slide = 0;
			}
		}
		if (index < 3)
		{
			chips.WriteYM2612(0, 0xA4 + index, uint8_t(frequency >> 8));
			chips.WriteYM2612(0, 0xA0 + index, uint8_t(frequency));
		}
		else if (Writable(index))
		{
			chips.WriteYM2612(1, 0xA6, uint8_t(frequency >> 8));
			chips.WriteYM2612(1, 0xA2, uint8_t(frequency));
		}
		KeyFM(index, true);
		return;
	}
	// PSG_Parse_PlayNote and PSGN_Parse_PlayNote (:2141-2181, :2493-2507): a note after a release
	// restarts the envelope (and a tone channel's vibrato delay); a tone note restarts the vibrato.
	if (ch.restart)
	{
		ch.restart = false;
		ch.env_step = 0;
		if (index != 9) ch.delay = VibratoDelay(ch.vibrato);
	}
	if (index == 9)
	{
		chips.WritePSG(uint8_t(0xE0 | (pitch & 7)));
	}
	else
	{
		ch.effect_step = 0;
		const int note = pitch + ch.transpose - 21;
		if (note >= 0 && size_t(note) < m_bank->psg.size()) ch.frequency = (m_bank->psg[note] + ch.detune) & 0xFFFF;
	}
	ch.gate &= 0x80;
}

// The end of a channel's stream (FFh 0000h). An FM channel isn't keyed off: the music's gets its
// instrument at volume 0 (YM1_Parse_TrackDone, YM2_Parse_LoadSilent, :958-962, :1347-1349). At the
// end of a type 2 effect on FM4 or FM5 the channel gets back the music's pan and the music's
// instrument at its volume unscaled, or at volume 0 once the music has ended on it (:1330-1345),
// cutting the effect's release. A DAC sample in progress plays on (:1954-1958); a PSG channel is
// silenced (:2075-2080).
void Sequencer::End(Channel& ch, int index)
{
	ch.stream = nullptr;
	if (index < 5)
	{
		if (!m_sfx)
		{
			LoadInstrument(ch, index, 0);
			return;
		}
		auto& music = m_channels[index];
		chips.WriteYM2612(1, 0xB4 + index - 3, music.pan);
		LoadInstrument(music, index, music.stream ? music.volume : 0);
	}
	else if (index >= 6)
	{
		chips.WritePSG(uint8_t(0x9F | ((index - 6) << 5)));
	}
}

// The vibrato's step this tick (YM1_Vibrato, YM2_Vibrato, :1170-1201, :1577-1610; the PSG's,
// :2211-2240): the delay counts down first. The tables lie one after the other, each ended by 80h
// (start again) or 81h (stay).
int Sequencer::VibratoStep(Channel& ch)
{
	if (ch.delay)
	{
		--ch.delay;
		return 0;
	}
	const auto& table = m_bank->effect_bytes;
	const size_t start = table.start[(ch.vibrato >> 4) & 15];
	auto at = [&](size_t step) { return start + step < table.bytes.size() ? table.bytes[start + step] : uint8_t(0x81); };
	uint8_t value = at(ch.effect_step & 255);
	if (value == 0x80)
	{
		ch.effect_step = 0;
		value = at(0);
		if (value == 0x80) return 0;
	}
	if (value == 0x81) return 0;
	++ch.effect_step;
	return int8_t(value);
}

// An FM channel's tick after its events (YM1_Parse_HeldNote, YM2_Parse_HeldNote, :1083-1252,
// :1493-1644), every tick until its stream ends, notes, rests and the time before the first note
// alike: the slide, the vibrato, the frequency written, and on the last tick of a fade step the
// instrument reloaded at the fade's level so far (but for a type 2 effect's channel).
void Sequencer::UpdatePitch(Channel& ch, int index)
{
	if (ch.slide)
	{
		// The slide steps towards its target, across octaves by moving the F-number between 26Ah
		// and 4D4h, and ends at the target once a step reaches or passes it.
		const int from = ch.frequency;
		const int step = from >= ch.slide ? 0xFF00 | (-ch.speed & 255) : ch.speed;
		const int to = (from + step) & 0xFFFF;
		if (((from - ch.slide) ^ (to - ch.slide)) & 0x8000)
		{
			ch.frequency = ch.slide;
			ch.slide = 0;
		}
		else
		{
			const int fnum = to & 0x7FF;
			ch.frequency = (to + (fnum >= 0x4D4 ? 0x596 : fnum < 0x26A ? 0xFA6A : 0)) & 0xFFFF;
		}
	}
	ch.frequency = (ch.frequency + VibratoStep(ch)) & 0xFFFF;
	WritePitch(ch, index);
	if (!m_sfx && m_fade_timer == 0) LoadInstrument(ch, index, ch.volume);
}

uint8_t Sequencer::EnvelopeByte(const Channel& ch) const
{
	const auto& table = m_bank->envelope_bytes;
	const size_t at = table.start[ch.envelope & 15] + (ch.env_step & 255);
	// Past the last envelope the Z80 driver reads channel state: hold, silent.
	return at < table.bytes.size() ? table.bytes[at] : uint8_t(0x80);
}

// A PSG channel's tick after its events (PSG_Parse_HeldNote, PSGN_Parse_HeldNote, :2209-2367,
// :2535-2618), every tick until its stream ends, rests and the time before the first note alike:
// the vibrato (tone channels), the envelope's step, the level from it, the volume and the music
// level (but on PSG3), then the release: at the key-off point, or on the note's last tick, a note
// neither held nor a rest's nor released already skips its envelope to the release part. On the
// last tick of a fade step the volume drops a step (but on PSG3). Then the tone and the level are
// written.
void Sequencer::UpdatePSG(Channel& ch, int index)
{
	if (index != 9) ch.frequency = (ch.frequency - VibratoStep(ch)) & 0xFFFF;
	const uint8_t step = EnvelopeByte(ch);
	if (!(step & 128)) ++ch.env_step;
	const int attenuation = (15 - (step & 127)) & 255;
	int level = ch.volume >= attenuation ? ch.volume - attenuation : 0;
	level = std::max(0, level + (index == 8 ? 15 : m_level) - 15);
	if (!ch.gate && (!ch.remaining || ch.remaining == ch.release))
	{
		ch.restart = true;
		ch.gate = 2;
		while (!(EnvelopeByte(ch) & 128)) ++ch.env_step;
		++ch.env_step;
	}
	if (m_fade_timer == 0 && index != 8 && ch.volume) --ch.volume;
	if (index != 9) WritePitch(ch, index);
	chips.WritePSG(uint8_t(0x90 | ((index - 6) << 5) | ((15 - level) & 15)));
}

void Sequencer::Step(Channel& ch, int index)
{
	if (!ch.stream) return;
	if (index <= 5) Release(ch, index);

	// Bound malformed marker cycles that never reach a timed event.
	int budget = 1024;
	while (!ch.remaining)
	{
		Event event{Op::End};
		if (--budget && ch.pc < ch.stream->size())
		{
			ch.current = ch.pc;
			event = (*ch.stream)[ch.pc++];
		}
		// Each event an FM channel reads restarts its vibrato (YM1_Parsing_Start, :933-937).
		if (index < 5)
		{
			ch.effect_step = 0;
			ch.delay = VibratoDelay(ch.vibrato);
		}
		const int value = event.value;
		switch (event.op)
		{
		case Op::Note:
		case Op::Rest:
			// A zero-length note sets the starting pitch for a slide in this same tick.
			if (event.length >= 0) ch.duration = event.length;
			ch.remaining = ch.duration;
			if (event.op == Op::Note) Note(ch, index, value);
			// A PSG rest carries the note on, and keeps it from its release (PSG_Parse_KeepInstr)
			else if (index >= 6) ch.gate |= 1;
			if (index <= 5) Release(ch, index);
			break;
		case Op::Instrument: ch.instrument = value; break;
		case Op::Volume:
			if (index < 5)
			{
				LoadInstrument(ch, index, value & 15);
			}
			else if (index > 5)
			{
				// PSG_LoadInstrument (:2389-2423): during a fade only PSG3's volume changes.
				// The envelope changes and keeps its step.
				if (index == 8 || !m_fading) ch.volume = value & 15;
				ch.envelope = value >> 4;
			}
			break;
		case Op::KeyOff:
			ch.release = value & 127;
			ch.gate = value & 128;
			break;
		case Op::Slide: ch.speed = value; break;
		case Op::Vibrato: ch.vibrato = value; break;
		case Op::Pan:
			// YM1_SetStereo writes FM1-FM3's pan; YM2_SetStereo keeps FM4-FM6's too (:2691-2719).
			if (index < 3)
			{
				chips.WriteYM2612(0, 0xB4 + index, value);
			}
			else if (index < 6)
			{
				ch.pan = value & 0xC0;
				WriteFM(index, 0xB4, ch.pan);
			}
			else if (index < 9) SetTimer(value);
			break;
		case Op::Transpose:
			ch.transpose = (value & 15) - ((value & 128) ? 16 : 0);
			ch.detune = (value >> 4) & 7;
			break;
		case Op::MarkerA: ch.a = ch.pc; break;
		case Op::MarkerB:
			ch.b = ch.pc;
			ch.once_a = ch.once_b = false;
			break;
		case Op::OnceA:
			if (std::exchange(ch.once_a, true)) ch.pc = event.target;
			break;
		case Op::OnceB:
			if (std::exchange(ch.once_b, true)) ch.pc = event.target;
			break;
		case Op::Marker: break;
		case Op::JumpA: ch.pc = ch.a; break;
		case Op::JumpB: ch.pc = ch.b; break;
		case Op::Begin:
			ch.loop = ch.pc;
			ch.repeats = value;
			break;
		case Op::Repeat:
			if (ch.repeats > 0 && --ch.repeats) ch.pc = ch.loop;
			break;
		case Op::Chain:
			m_pending = value;
			[[fallthrough]];
		case Op::End:
			End(ch, index);
			return;
		}
	}
	--ch.remaining;
	if (index < 5) UpdatePitch(ch, index);
	else if (index > 5) UpdatePSG(ch, index);
}

// UpdateSound (:648-749). Returns false when it leaves Timer B's overflow flag set, at the end of a
// fade (:694-697 skip YM_LoadTimerB, :705): Main_Loop then runs the next tick at once.
bool Sequencer::Tick()
{
	m_loads = 0;
	// The fade-in counts every tick, stepping the level up each time it reaches its rate (:652-668).
	m_ramp = (m_ramp + 1) & 255;
	const int rate = (m_fade_in >> 4) * 4;
	if (rate && m_ramp == rate)
	{
		m_ramp = 0;
		if (m_level != 15)
		{
			++m_level;
			Refresh();
		}
	}
	if (m_autofade && !--m_autofade) FadeOut();
	if (m_fading)
	{
		if (m_fade_timer) --m_fade_timer;
		else
		{
			m_fade_timer = FADE_LENGTH;
			if (++m_fade == 12)
			{
				// StopMusic, then no channel parses this tick
				StopMusic();
				return false;
			}
		}
	}
	m_sfx = false;
	for (int i = 0; i < 10; ++i) Step(m_channels[i], i);
	m_sfx = true;
	for (int i = 0; i < 3; ++i) Step(m_overlay[i], i + 3);
	return true;
}

// Main_CheckOps after a tick (:37-43): a track's chained command, then the DAC sample the tick (or
// the command) asked for. A chained mute leaves that sample for the command that ends it.
void Sequencer::CheckOps()
{
	if (m_pending) Run(std::exchange(m_pending, uint8_t(0)), 0, false);
	if (!m_muted) LoadSample();
}

// Main_Loop with Timer B's flag set: a tick and Main_CheckOps, again while the flag stays set.
void Sequencer::Update()
{
	bool again = true;
	while (again && !m_muted)
	{
		again = !Tick();
		CheckOps();
	}
}

void Sequencer::RenderPCM(int16_t* output, size_t frames)
{
	// A mute holds the DAC at its byte: Mute_WaitForOp streams none.
	while (frames && m_dac && !m_muted)
	{
		if (m_dac_time <= 0)
		{
			// The last byte stays on the DAC.
			if (m_dac_cursor == m_dac->data.size())
			{
				m_dac = nullptr;
				break;
			}
			chips.WriteYM2612(0, 0x2A, m_dac->data[m_dac_cursor++]);
			m_dac_time += m_rate * 15 * m_dac->cycles;
			if (m_dac_time <= 0) continue;
		}
		const auto count = std::min(frames, size_t((m_dac_time + MASTER - 1) / MASTER));
		chips.Render(output, count);
		m_dac_time -= int64_t(count) * MASTER;
		frames -= count;
		output += 2 * count;
	}
	if (frames) chips.Render(output, frames);
}

void Sequencer::Render(int16_t* output, size_t frames)
{
	while (frames && m_period)
	{
		if (m_tick_time <= 0)
		{
			// Timer B reloaded as it overflowed, from 26h as it was then: a tempo the tick sets (a
			// PSG FAh, a chained track) takes effect from the overflow after next.
			const int64_t period = m_period;
			// Timer B runs on through a mute; a tick falling due waits for the next command.
			if (m_muted) m_tick_due = true;
			else Update();
			m_tick_time += period;
		}
		const auto count = std::min(frames, size_t((m_tick_time + MASTER - 1) / MASTER));
		RenderPCM(output, count);
		m_tick_time -= int64_t(count) * MASTER;
		frames -= count;
		output += 2 * count;
	}
	if (frames) chips.Render(output, frames);
}

}
