#ifndef _CUBE_SOUND_CHIPS_H_
#define _CUBE_SOUND_CHIPS_H_

#include <emu76489.h>
#include <ymfm_opn.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace Cube {

class SoundChips
{
public:
	explicit SoundChips(uint32_t sample_rate);
	void Reset();
	void WriteYM2612(uint8_t bank, uint8_t reg, uint8_t value);
	void WritePSG(uint8_t value);
	void Render(int16_t* output, std::size_t frames);

private:
	ymfm::ymfm_interface m_interface;
	ymfm::ym2612 m_fm;
	SNG m_psg{};
	const uint32_t m_rate;
	const uint32_t m_fm_rate;
	const double m_dc_weight;
	uint32_t m_phase = 0;
	uint64_t m_psg_phase = 0;
	double m_psg_last = 0;
	ymfm::ym2612::output_data m_previous{}, m_current{};
	std::array<double, 2> m_dc{};
	// FM keys written off since the last chip sample, and key-ons held until the next one
	uint8_t m_released = 0, m_held = 0;
	std::array<uint8_t, 8> m_held_key_on{};
};

}

#endif // _CUBE_SOUND_CHIPS_H_
