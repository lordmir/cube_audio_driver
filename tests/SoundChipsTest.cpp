#include <cube_audio_driver/Driver.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <vector>

#define CHECK(condition) do { if (!(condition)) { std::cerr << #condition << " failed at " << __LINE__ << '\n'; return 1; } } while (false)

namespace
{
	void StartFM(CubeDriver* driver, uint8_t bank)
	{
		// Algorithm 7, one audible carrier, hard left on FM1 or hard right on FM4.
		auto write = [&](uint8_t reg, uint8_t value)
		{
			Cube_WriteYM2612(driver, bank, reg, value);
		};
		for (int offset = 0; offset < 16; offset += 4)
		{
			write(0x30 + offset, 1);
			write(0x40 + offset, offset == 12 ? 0 : 127);
			write(0x50 + offset, 31);
			write(0x80 + offset, 15);  // RR 15: a key-off silences the channel at once
		}
		write(0xB0, 7);
		write(0xB4, bank ? 0x40 : 0x80);
		write(0xA4, 0x24);
		write(0xA0, 0x3B);
		Cube_WriteYM2612(driver, 0, 0x28, bank ? 0xF4 : 0xF0);
	}

	void StartPSG(CubeDriver* driver)
	{
		// Tone 1 period 254, approximately 440 Hz.
		for (auto byte : {0x8E, 0x0F, 0x90})
		{
			Cube_WritePSG(driver, byte);
		}
	}

	int Crossings(const std::vector<int16_t>& samples, int side)
	{
		int count = 0;
		for (std::size_t i = side + 2; i < samples.size(); i += 2)
		{
			if (samples[i - 2] <= 0 && samples[i] > 0)
			{
				++count;
			}
		}
		return count;
	}
}

int main()
{
	using Driver = std::unique_ptr<CubeDriver, decltype(&Cube_Destroy)>;
	CHECK(!Cube_Create(384001));
	CHECK(Cube_WritePSG(nullptr, 0) == CUBE_INVALID_ARGUMENT);
	for (auto rate : {44100, 48000, 96000})
	{
		Driver driver(Cube_Create(rate), Cube_Destroy);
		auto* d = driver.get();
		CHECK(d);
		CHECK(Cube_WriteYM2612(d, 2, 0, 0) == CUBE_INVALID_ARGUMENT);
		const std::size_t frames = rate / 10;
		std::vector<int16_t> samples(frames * 2);
		auto render = [&] { return Cube_Render(d, samples.data(), frames) == CUBE_OK; };
		auto silent = [&] { return std::all_of(samples.begin(), samples.end(), [](auto s) { return s == 0; }); };
		// Like the Z80 driver's, a stop keys the FM channels off and silences the PSG but resets
		// nothing; the output's DC filter then settles to silence.
		auto stopped = [&] { return Cube_Command(d, CUBE_STOP, 0) == CUBE_OK && render() && render() && render() && silent(); };

		StartPSG(d);
		CHECK(render());
		CHECK(std::abs(Crossings(samples, 0) - 44) <= 1);
		for (std::size_t i = 0; i < samples.size(); i += 2)
		{
			CHECK(samples[i] == samples[i + 1]);
		}
		CHECK(stopped());
		for (int bank : {0, 1})
		{
			StartFM(d, bank);
			CHECK(render());
			CHECK(std::abs(Crossings(samples, bank) - 44) <= 1);
			for (std::size_t i = 1 - bank; i < samples.size(); i += 2)
			{
				CHECK(samples[i] == 0);
			}
			CHECK(stopped());
		}

		Cube_WriteYM2612(d, 0, 0x2B, 0x80);
		Cube_WriteYM2612(d, 0, 0x2A, 0xFF);
		CHECK(render() && *std::max_element(samples.begin(), samples.end()) > 1000);
		// A stop leaves the DAC at its value, as the Z80 driver does; 80h is its silence.
		Cube_WriteYM2612(d, 0, 0x2A, 0x80);
		CHECK(stopped());
		for (auto byte : {0xE0, 0x04, 0xFF, 0x00})
		{
			Cube_WritePSG(d, byte);
		}
		CHECK(render() && Crossings(samples, 0) > 5);

		Driver whole(Cube_Create(rate), Cube_Destroy);
		Driver split(Cube_Create(rate), Cube_Destroy);
		for (auto* chip : {whole.get(), split.get()})
		{
			StartFM(chip, 0);
			StartPSG(chip);
		}
		std::vector<int16_t> reference(samples.size());
		Cube_Render(whole.get(), reference.data(), frames);
		Cube_Render(split.get(), samples.data(), 137);
		Cube_Render(split.get(), samples.data() + 274, frames - 137);
		CHECK(samples == reference);

		// A key-off and key-on written between two chip samples (as the sequencer does when a note
		// with release point 0 follows another) restarts the envelope, as on hardware, where the
		// Z80 driver's two writes are several samples apart. A decaying note comes back to full
		// level instead of carrying on its decay (the warp pad sound, sfx 4D).
		Driver retrigger(Cube_Create(rate), Cube_Destroy);
		auto* r = retrigger.get();
		auto write = [&](uint8_t reg, uint8_t value) { Cube_WriteYM2612(r, 0, reg, value); };
		for (int offset = 0; offset < 16; offset += 4)
		{
			write(0x30 + offset, 1);
			write(0x40 + offset, offset == 12 ? 0 : 127);
			write(0x50 + offset, 31);   // AR 31: the attack is instant
			write(0x60 + offset, 18);   // D1R 18 down to SL 15: the note decays to silence
			write(0x80 + offset, 0xFF);
		}
		write(0xB0, 7);
		write(0xB4, 0xC0);
		write(0xA4, 0x24);
		write(0xA0, 0x3B);
		write(0x28, 0xF0);
		const std::size_t window = rate / 100;
		auto peak = [&]
		{
			int high = 0;
			for (std::size_t i = 0; i < 2 * window; ++i) high = std::max(high, std::abs(int(samples[i])));
			return high;
		};
		CHECK(Cube_Render(r, samples.data(), window) == CUBE_OK);
		const int attack = peak();
		for (int i = 0; i < 10; ++i) CHECK(Cube_Render(r, samples.data(), window) == CUBE_OK);
		const int decayed = peak();
		write(0x28, 0x00);
		write(0x28, 0xF0);
		CHECK(Cube_Render(r, samples.data(), window) == CUBE_OK);
		const int restarted = peak();
		std::cerr << rate << ": attack " << attack << " decayed " << decayed << " restarted " << restarted << '\n';
		CHECK(decayed * 4 < attack);
		CHECK(restarted * 4 > attack * 3);
	}
	return 0;
}
