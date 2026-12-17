#include "Sequencer.h"

#include <algorithm>
#include <utility>

namespace Cube {

namespace
{
	constexpr int64_t MASTER = 53693175;
	constexpr int FADE_INTERVAL = 0x12 + 1;

	uint8_t Key(int index)
	{
		return index < 3 ? index : index + 1;
	}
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

void Sequencer::Stop()
{
	m_channels = {};
	m_overlay = {};
	m_pending = 0;
	m_tick_time = m_period = 0;
	m_autofade = m_fade = m_fade_timer = 0;
	chips.Reset();
}

bool Sequencer::Playing() const
{
	auto active = [](const Channel& ch) { return ch.stream != nullptr; };
	return std::any_of(m_channels.begin(), m_channels.end(), active) ||
		std::any_of(m_overlay.begin(), m_overlay.end(), active);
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

CubeResult Sequencer::Command(uint8_t command, uint8_t parameter)
{
	switch (command)
	{
	case 0: return CUBE_INVALID_ARGUMENT;
	case CUBE_SET_LEVEL:
		m_level = parameter & 15;
		Refresh();
		return CUBE_OK;
	case CUBE_STOP:
	case CUBE_MUTE:
		Stop();
		return CUBE_OK;
	case CUBE_FADE_OUT:
		m_fade_timer = FADE_INTERVAL;
		return CUBE_OK;
	default: break;
	}
	if (command > 0x7A) return CUBE_UNSUPPORTED;
	if (!m_tracks[command]) return CUBE_INVALID_TRACK;
	if (!m_bank) return CUBE_MISSING_BANK;
	const auto& track = *m_tracks[command];
	if (track.type == 0)
	{
		Stop();
		m_autofade = track.info.autofade_frames;
		m_level = m_fade_in & 15;
		m_ramp = 0;
	}
	if (!m_period) SetTimer(track.info.tempo + 3);
	for (int i = 0; i < 10; ++i)
	{
		const auto& stream = track.channels[i];
		if (stream.empty() || stream.front().op == Op::End) continue;
		auto& ch = track.type == 2 ? m_overlay[i - 3] : m_channels[i];
		// Key the FM channel off so the effect's first note retriggers its envelope. A PSG channel
		// keeps sounding until the effect's first tick sets its level (InitChannelDataForSFX writes
		// nothing to the chips): muting it here cut a restarted effect for up to a tick.
		if (track.type != 0) Release(ch, i, i < 6);
		ch = {};
		ch.stream = &stream;
	}
	return CUBE_OK;
}

void Sequencer::WritePatch(const Channel& ch, int index)
{
	const auto& patch = m_bank->patches[ch.instrument];
	if (!patch.present) return;
	const int level = std::clamp(m_level + ch.volume - 15 - m_fade, 0, 15);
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
	chips.WriteYM2612(index / 3, 0xB4 + index % 3, ch.pan);
}

void Sequencer::Refresh()
{
	if (!m_bank) return;
	for (int i = 0; i < 5; ++i)
	{
		const auto& ch = i >= 3 && m_overlay[i - 3].stream ? m_overlay[i - 3] : m_channels[i];
		if (ch.stream) WritePatch(ch, i);
	}
}

void Sequencer::WritePitch(const Channel& ch, int index)
{
	if (index < 5)
	{
		chips.WriteYM2612(index / 3, 0xA4 + index % 3, ch.frequency >> 8);
		chips.WriteYM2612(index / 3, 0xA0 + index % 3, ch.frequency & 255);
	}
	else if (index >= 6 && index < 9)
	{
		chips.WritePSG(0x80 | ((index - 6) << 5) | (ch.frequency & 15));
		chips.WritePSG((ch.frequency >> 4) & 63);
	}
}

void Sequencer::WriteLevel(Channel& ch, int index)
{
	const auto& env = m_bank->envelopes[ch.envelope];
	const auto& steps = ch.keyed ? env.attack : env.release;
	int level = 0;
	if (!steps.empty() && ch.sounding)
	{
		level = std::max(0, ch.volume + steps[ch.env_step] - 15);
		if (ch.env_step + 1 < steps.size()) ++ch.env_step;
		if (index != 8) level = std::max(0, level + m_level - 15 - m_fade);
	}
	chips.WritePSG(0x90 | ((index - 6) << 5) | (15 - level));
}

void Sequencer::Release(Channel& ch, int index, bool audible)
{
	ch.keyed = false;
	ch.env_step = 0;
	ch.sample = nullptr;
	if (!audible) return;
	if (index < 5) chips.WriteYM2612(0, 0x28, Key(index));
	if (index == 5) chips.WriteYM2612(0, 0x2A, 128);
}

void Sequencer::Note(Channel& ch, int index, int pitch, bool audible)
{
	ch.effect_step = 0;
	ch.delay = std::max(0, (ch.vibrato & 15) * 2 - 1);
	if (index == 5)
	{
		const auto& sample = m_samples[pitch + 1];
		ch.sample = sample.data.empty() ? nullptr : &sample;
		ch.cursor = 0;
		ch.sample_time = 0;
		if (audible) chips.WriteYM2612(0, 0x2B, 0x80);
	}
	else if (index == 9)
	{
		chips.WritePSG(0xE0 | (pitch & 7));
	}
	else
	{
		const bool fm = index < 5;
		const auto& table = fm ? m_bank->fm : m_bank->psg;
		const int note = pitch + ch.transpose - (fm ? 0 : 21);
		if (note < 0 || size_t(note) >= table.size() || (fm && !m_bank->patches[ch.instrument].present))
		{
			Release(ch, index, audible);
			ch.sounding = false;
			return;
		}
		ch.target = table[note] + ch.detune * (fm ? 2 : 1);
		if (!ch.sounding || !ch.speed || !fm) ch.frequency = ch.target;
		if (audible && fm)
		{
			WritePatch(ch, index);
			WritePitch(ch, index);
			chips.WriteYM2612(0, 0x28, 0xF0 | Key(index));
		}
	}
	if (!ch.keyed) ch.env_step = 0;
	ch.keyed = ch.sounding = true;
}

void Sequencer::UpdatePitch(Channel& ch, int index)
{
	if (index < 5 && ch.speed && ch.target != ch.frequency)
	{
		const int delta = ch.target - ch.frequency;
		ch.frequency += std::clamp(delta, -ch.speed, ch.speed);
		if (ch.frequency != ch.target)
		{
			const int fnum = ch.frequency & 2047;
			if (fnum >= 0x4D4) ch.frequency += 0x596;
			else if (fnum < 0x26A) ch.frequency -= 0x596;
			if ((delta > 0) != (ch.frequency < ch.target)) ch.frequency = ch.target;
		}
	}
	if (ch.delay)
	{
		--ch.delay;
		return;
	}
	const int id = ch.vibrato >> 4;
	const auto& effect = m_bank->effects[id];
	if (ch.effect_step == effect.size() && m_bank->loop[id]) ch.effect_step = 0;
	if (ch.effect_step < effect.size())
	{
		const int delta = effect[ch.effect_step++];
		ch.frequency = std::clamp(ch.frequency + (index < 5 ? delta : -delta), 0, index < 5 ? 16383 : 1023);
	}
}

void Sequencer::Step(Channel& ch, int index, bool audible)
{
	if (!ch.stream) return;
	if (ch.keyed && ch.remaining == ch.key_off) Release(ch, index, audible);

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
		const int value = event.value;
		switch (event.op)
		{
		case Op::Note:
		case Op::Rest:
			// A zero-length note sets the starting pitch for a slide in this same tick.
			if (event.length >= 0) ch.duration = event.length;
			ch.remaining = ch.duration;
			if (event.op == Op::Note) Note(ch, index, value, audible);
			if (ch.keyed && ch.remaining == ch.key_off) Release(ch, index, audible);
			break;
		case Op::Instrument: ch.instrument = value; break;
		case Op::Volume:
			ch.volume = value & 15;
			ch.envelope = value >> 4;
			ch.env_step = 0;
			if (audible && index < 5) WritePatch(ch, index);
			break;
		case Op::KeyOff: ch.key_off = (value & 128) ? -1 : value; break;
		case Op::Slide: ch.speed = value; break;
		case Op::Vibrato:
			ch.vibrato = value;
			ch.effect_step = 0;
			break;
		case Op::Pan:
			if (index < 6)
			{
				ch.pan = value;
				if (audible) chips.WriteYM2612(index / 3, 0xB4 + index % 3, value);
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
			Release(ch, index, audible);
			if (index >= 6) chips.WritePSG(0x9F | ((index - 6) << 5));
			ch.stream = nullptr;
			return;
		}
	}
	if (ch.sounding && index != 5 && index != 9)
	{
		UpdatePitch(ch, index);
		if (audible) WritePitch(ch, index);
	}
	if (index >= 6) WriteLevel(ch, index);
	--ch.remaining;
}

void Sequencer::Tick()
{
	const int interval = (m_fade_in >> 4) * 4;
	if (interval && m_level < 15 && ++m_ramp >= interval)
	{
		m_ramp = 0;
		++m_level;
		Refresh();
	}
	if (m_autofade && !--m_autofade) m_fade_timer = FADE_INTERVAL;
	if (m_fade_timer && !--m_fade_timer)
	{
		if (++m_fade == 12)
		{
			Stop();
			return;
		}
		m_fade_timer = FADE_INTERVAL;
		Refresh();
	}
	for (int i = 0; i < 10; ++i)
	{
		const bool covered = i >= 3 && i <= 5 && m_overlay[i - 3].stream;
		Step(m_channels[i], i, !covered);
	}
	for (int i = 0; i < 3; ++i)
	{
		auto& fx = m_overlay[i];
		if (!fx.stream) continue;
		Step(fx, i + 3, true);
		auto& music = m_channels[i + 3];
		if (!fx.stream && music.stream)
		{
			if (i == 2) chips.WriteYM2612(1, 0xB6, music.pan);
			else
			{
				// The Z80 driver gives the music back its pan and instrument but doesn't key its
				// note on again (sounddrv.asm, the end of a type 2 effect before
				// YM2_Parse_LoadSilent): a held note stays silent until the music's next note.
				WritePatch(music, i + 3);
				WritePitch(music, i + 3);
			}
		}
	}
	if (m_pending) Command(std::exchange(m_pending, 0), 0);
	if (!Playing()) Stop();
}

void Sequencer::RenderPCM(int16_t* output, size_t frames)
{
	auto& dac = m_overlay[2].stream ? m_overlay[2] : m_channels[5];
	while (frames && dac.sample)
	{
		if (dac.sample_time <= 0)
		{
			if (dac.cursor == dac.sample->data.size())
			{
				Release(dac, 5, true);
				break;
			}
			chips.WriteYM2612(0, 0x2A, dac.sample->data[dac.cursor++]);
			dac.sample_time += m_rate * 15 * dac.sample->cycles;
			if (dac.sample_time <= 0) continue;
		}
		const auto count = std::min(frames, size_t((dac.sample_time + MASTER - 1) / MASTER));
		chips.Render(output, count);
		dac.sample_time -= int64_t(count) * MASTER;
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
			Tick();
			if (!m_period) break;
			m_tick_time += m_period;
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
