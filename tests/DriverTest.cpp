#include <cube_audio_driver/Driver.h>

#include <array>
#include <memory>
#include <string_view>

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (false)

int main()
{
	CHECK(!Cube_Create(0));
	std::unique_ptr<CubeDriver, decltype(&Cube_Destroy)> driver(Cube_Create(48000), Cube_Destroy);
	auto* d = driver.get();
	CHECK(d);
	CubeTrackInfo info{};
	auto load = [&](std::string_view text)
	{
		return Cube_LoadTrack(d, 1, text.data(), text.size(), &info);
	};
	CHECK(Cube_Command(d, 1, 0) == CUBE_INVALID_TRACK);
	CHECK(load("channels: {fm1: []}") == CUBE_OK);
	CHECK(info.tempo == 200 && info.channels == 1 && info.autofade_frames == 0);
	CHECK(load("channels: [") == CUBE_INVALID_TRACK);
	CHECK(load("channels: {dac: 1}") == CUBE_INVALID_TRACK);
	CHECK(load("tempo: 256\nchannels: {}") == CUBE_INVALID_TRACK);
	CHECK(Cube_Command(d, 1, 0) == CUBE_MISSING_BANK);
	CHECK(Cube_Command(d, CUBE_PLAY_FIRST_SFX, 0) == CUBE_INVALID_TRACK);
	CHECK(Cube_Command(d, CUBE_SET_LEVEL, 15) == CUBE_OK);
	CHECK(Cube_Command(d, CUBE_STOP, 0) == CUBE_OK);
	CHECK(Cube_Command(d, CUBE_MUTE, 0) == CUBE_OK);
	std::array<int16_t, 5> buffer{1, 2, 3, 4, 5};
	CHECK(Cube_Render(d, buffer.data(), 2) == CUBE_OK);
	CHECK((buffer == std::array<int16_t, 5>{0, 0, 0, 0, 5}));
	return 0;
}
