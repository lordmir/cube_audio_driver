#include <cube_audio_driver/Driver.h>

#include "Sequencer.h"
#include <limits>
#include <utility>

struct CubeDriver : Cube::Sequencer
{
	using Sequencer::Sequencer;
};

CubeDriver* Cube_Create(uint32_t sample_rate)
{
	if (sample_rate < 8000 || sample_rate > 384000)
	{
		return nullptr;
	}
	try
	{
		return new CubeDriver(sample_rate);
	}
	catch (...)
	{
		return nullptr;
	}
}

void Cube_Destroy(CubeDriver* driver)
{
	delete driver;
}

CubeResult Cube_LoadDirectory(CubeDriver* driver, const char* directory)
{
	if (!driver || !directory || !*directory) return CUBE_INVALID_ARGUMENT;
	try
	{
		driver->LoadDirectory(directory);
		return CUBE_OK;
	}
	catch (const std::bad_alloc&) { return CUBE_OUT_OF_MEMORY; }
	catch (...) { return CUBE_INVALID_BANK; }
}

CubeResult Cube_LoadInstruments(CubeDriver* driver, const char* patches, size_t patches_size,
	const char* parameters, size_t parameters_size)
{
	if (!driver || !patches || !parameters) return CUBE_INVALID_ARGUMENT;
	try
	{
		driver->Load(Cube::ReadInstruments({patches, patches_size}, {parameters, parameters_size}));
		return CUBE_OK;
	}
	catch (const std::bad_alloc&) { return CUBE_OUT_OF_MEMORY; }
	catch (...) { return CUBE_INVALID_BANK; }
}

CubeResult Cube_LoadSamples(CubeDriver* driver, const char* directory, size_t directory_size,
	const uint8_t* bank0, size_t size0, const uint8_t* bank1, size_t size1)
{
	if (!driver || !directory || !bank0 || !bank1) return CUBE_INVALID_ARGUMENT;
	try
	{
		driver->Load(Cube::ReadSamples({directory, directory_size},
			{reinterpret_cast<const char*>(bank0), size0}, {reinterpret_cast<const char*>(bank1), size1}));
		return CUBE_OK;
	}
	catch (const std::bad_alloc&) { return CUBE_OUT_OF_MEMORY; }
	catch (...) { return CUBE_INVALID_BANK; }
}

namespace
{
	CubeResult Load(CubeDriver* driver, uint8_t command, const char* yaml, size_t size,
		CubeTrackInfo* info, uint8_t* detected_type)
	{
		if (!driver || !yaml || !info) return CUBE_INVALID_ARGUMENT;
		try
		{
			std::optional<bool> sfx;
			if (!detected_type) sfx = command >= CUBE_PLAY_FIRST_SFX;
			auto track = Cube::ReadTrack({yaml, size}, sfx);
			const auto header = track.info;
			const auto type = static_cast<uint8_t>(track.type);
			if (detected_type) command = type ? CUBE_PLAY_FIRST_SFX : CUBE_PLAY_FIRST_TRACK;
			driver->Load(command, std::move(track));
			if (detected_type) *detected_type = type;
			*info = header;
			return CUBE_OK;
		}
		catch (const std::bad_alloc&) { return CUBE_OUT_OF_MEMORY; }
		catch (...) { return CUBE_INVALID_TRACK; }
	}
}

CubeResult Cube_LoadStandalone(CubeDriver* driver, const char* yaml, size_t size,
	CubeTrackInfo* info, uint8_t* type)
{
	if (!type) return CUBE_INVALID_ARGUMENT;
	return Load(driver, 0, yaml, size, info, type);
}

CubeResult Cube_LoadTrack(CubeDriver* driver, uint8_t command, const char* yaml,
	size_t size, CubeTrackInfo* info)
{
	if (!command || command > 0x7A) return CUBE_INVALID_ARGUMENT;
	return Load(driver, command, yaml, size, info, nullptr);
}

CubeResult Cube_SetFadeIn(CubeDriver* driver, uint8_t parameters)
{
	if (!driver) return CUBE_INVALID_ARGUMENT;
	driver->SetFadeIn(parameters);
	return CUBE_OK;
}

int Cube_UsesSamples(const CubeDriver* driver, uint8_t command)
{
	return driver && driver->UsesSamples(command);
}

int Cube_IsPlaying(const CubeDriver* driver)
{
	return driver && driver->Playing();
}

int Cube_GetChannelEvent(const CubeDriver* driver, uint8_t channel, int offset, CubeChannelEvent* event)
{
	if (!driver || !event || channel >= 10) return 0;
	Cube::ChannelEvent current;
	if (!driver->GetChannelEvent(channel, offset, current)) return 0;
	event->type = static_cast<CubeEventType>(current.op);
	event->value = current.value;
	event->length = current.length;
	event->index = current.index;
	return 1;
}

CubeResult Cube_Command(CubeDriver* driver, uint8_t command, uint8_t parameter)
{
	return driver ? driver->Command(command, parameter) : CUBE_INVALID_ARGUMENT;
}

CubeResult Cube_WriteYM2612(CubeDriver* driver, uint8_t bank, uint8_t reg, uint8_t value)
{
	if (!driver || bank > 1)
	{
		return CUBE_INVALID_ARGUMENT;
	}
	driver->chips.WriteYM2612(bank, reg, value);
	return CUBE_OK;
}

CubeResult Cube_WritePSG(CubeDriver* driver, uint8_t value)
{
	if (!driver)
	{
		return CUBE_INVALID_ARGUMENT;
	}
	driver->chips.WritePSG(value);
	return CUBE_OK;
}

CubeResult Cube_Render(CubeDriver* driver, int16_t* output, size_t frames)
{
	if (!driver || !output || frames > std::numeric_limits<size_t>::max() / (2 * sizeof(*output)))
	{
		return CUBE_INVALID_ARGUMENT;
	}
	driver->Render(output, frames);
	return CUBE_OK;
}
