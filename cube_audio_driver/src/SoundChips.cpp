#include "SoundChips.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace Cube {

namespace
{
	constexpr uint32_t NTSC_CLOCK = 53693175;
	constexpr uint32_t FM_CLOCK = NTSC_CLOCK / 7;
	constexpr uint32_t PSG_CLOCK = NTSC_CLOCK / 15;
}

SoundChips::SoundChips(uint32_t sample_rate)
	: m_fm(m_interface),
	  m_rate(sample_rate),
	  m_fm_rate(m_fm.sample_rate(FM_CLOCK)),
	  m_dc_weight(1.0 - std::exp(-2.0 * std::numbers::pi * 15.0 / sample_rate))
{
	Reset();
}

void SoundChips::Reset()
{
	m_fm.reset();
	// ymfm resets the FM engine separately from the DAC registers.
	WriteYM2612(0, 0x2B, 0);
	WriteYM2612(0, 0x2A, 0x80);
	WriteYM2612(0, 0x2C, 0);
	m_psg.clk = PSG_CLOCK;
	// Run the PSG one chip step (clock / 16) per SNG_calc, and average the steps that fall in each
	// output sample (a box filter) instead of keeping only the last: point sampling folds a square
	// wave's harmonics above the output's Nyquist frequency back into the audible band.
	m_psg.rate = PSG_CLOCK / 16;
	SNG_set_quality(&m_psg, 0);
	SNG_reset(&m_psg);
	m_psg_phase = 0;

	// Start the DC filter at the YM2612's non-zero idle DAC output.
	m_fm.generate(&m_current);
	m_previous = m_current;
	m_phase = 0;
	for (std::size_t side = 0; side < 2; ++side)
	{
		m_dc[side] = m_current.data[side];
	}
}

void SoundChips::WriteYM2612(uint8_t bank, uint8_t reg, uint8_t value)
{
	m_fm.write(bank * 2, reg);
	m_fm.write(bank * 2 + 1, value);
}

void SoundChips::WritePSG(uint8_t value)
{
	// emu76489 treats all continuation bytes as high bits of a tone period.
	// Re-latch volume/noise instead, avoiding an invalid fourth tone index.
	if (!(value & 0x80) && ((m_psg.adr & 1) || m_psg.adr == 6))
	{
		value = static_cast<uint8_t>(0x80 | (m_psg.adr << 4) | (value & 0x0F));
	}
	SNG_writeIO(&m_psg, value);
}

void SoundChips::Render(int16_t* output, std::size_t frames)
{
	for (std::size_t i = 0; i < frames; ++i)
	{
		m_phase += m_fm_rate;
		while (m_phase >= m_rate)
		{
			m_phase -= m_rate;
			m_previous = m_current;
			m_fm.generate(&m_current);
		}
		const double fraction = static_cast<double>(m_phase) / m_rate;
		int32_t psg_sum = 0, steps = 0;
		for (m_psg_phase += PSG_CLOCK; m_psg_phase >= 16ull * m_rate; m_psg_phase -= 16ull * m_rate, ++steps)
		{
			psg_sum += SNG_calc(&m_psg);
		}
		const double psg = steps ? static_cast<double>(psg_sum) / steps : m_psg_last;
		m_psg_last = psg;
		for (std::size_t side = 0; side < 2; ++side)
		{
			const double fm = m_previous.data[side] +
				fraction * (m_current.data[side] - m_previous.data[side]);
			const double sample = fm + psg - m_dc[side];
			m_dc[side] += sample * m_dc_weight;
			*output++ = static_cast<int16_t>(std::clamp(sample, -32768.0, 32767.0));
		}
	}
}

}
