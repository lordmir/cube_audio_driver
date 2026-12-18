// Stands in for SoundChips.cpp in register_test: the sequencer's chip writes are recorded instead of
// played, so a test can check them against the Z80 driver's.
#include "RecordingChips.h"
#include "SoundChips.h"

namespace RegisterTest {
std::vector<Write> writes;
}

namespace Cube {

SoundChips::SoundChips(uint32_t sample_rate)
	: m_fm(m_interface), m_rate(sample_rate), m_fm_rate(0), m_dc_weight(0)
{
}

void SoundChips::Reset()
{
	RegisterTest::writes.push_back({'R', 0, 0, 0});
}

void SoundChips::WriteYM2612(uint8_t bank, uint8_t reg, uint8_t value)
{
	RegisterTest::writes.push_back({'Y', bank, reg, value});
}

void SoundChips::WritePSG(uint8_t value)
{
	RegisterTest::writes.push_back({'P', 0, 0, value});
}

void SoundChips::Render(int16_t* output, std::size_t frames)
{
	std::fill(output, output + 2 * frames, int16_t(0));
}

}
