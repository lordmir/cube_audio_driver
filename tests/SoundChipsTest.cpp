#include <cube_audio_driver/Driver.h>

#include <algorithm>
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

		StartPSG(d);
		CHECK(render());
		CHECK(std::abs(Crossings(samples, 0) - 44) <= 1);
		for (std::size_t i = 0; i < samples.size(); i += 2)
		{
			CHECK(samples[i] == samples[i + 1]);
		}
		CHECK(Cube_Command(d, CUBE_STOP, 0) == CUBE_OK);
		CHECK(render() && silent());
		for (int bank : {0, 1})
		{
			StartFM(d, bank);
			CHECK(render());
			CHECK(std::abs(Crossings(samples, bank) - 44) <= 1);
			for (std::size_t i = 1 - bank; i < samples.size(); i += 2)
			{
				CHECK(samples[i] == 0);
			}
			CHECK(Cube_Command(d, CUBE_MUTE, 0) == CUBE_OK);
			CHECK(render() && silent());
		}

		Cube_WriteYM2612(d, 0, 0x2B, 0x80);
		Cube_WriteYM2612(d, 0, 0x2A, 0xFF);
		CHECK(render() && *std::max_element(samples.begin(), samples.end()) > 1000);
		Cube_Command(d, CUBE_STOP, 0);
		CHECK(render() && silent());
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
	}
	return 0;
}
