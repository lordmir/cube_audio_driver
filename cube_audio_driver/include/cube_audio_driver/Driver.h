#ifndef _CUBE_DRIVER_H_
#define _CUBE_DRIVER_H_

#include <stddef.h>
#include <stdint.h>

#if defined(CUBE_AUDIO_STATIC)
#define CUBE_API
#elif defined(_WIN32)
#ifdef COMPILEDLL
#define CUBE_API __declspec(dllexport)
#else
#define CUBE_API __declspec(dllimport)
#endif
#else
#define CUBE_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CubeDriver CubeDriver;

typedef enum CubeResult
{
	CUBE_OK,
	CUBE_INVALID_ARGUMENT,
	CUBE_INVALID_TRACK,
	CUBE_UNSUPPORTED,
	CUBE_OUT_OF_MEMORY,
	CUBE_MISSING_BANK,
	CUBE_INVALID_BANK
} CubeResult;

typedef enum CubeCommand
{
	CUBE_PLAY_FIRST_TRACK = 0x01,
	CUBE_PLAY_FIRST_SFX = 0x41,
	CUBE_SET_LEVEL = 0xF0,
	CUBE_FADE_OUT = 0xFD,
	CUBE_STOP = 0xFE,
	CUBE_MUTE = 0xFF
} CubeCommand;

typedef struct CubeTrackInfo
{
	uint8_t tempo;
	uint8_t channels;
	uint16_t autofade_frames;
} CubeTrackInfo;

typedef enum CubeEventType
{
	CUBE_EVENT_NOTE,
	CUBE_EVENT_REST,
	CUBE_EVENT_INSTRUMENT,
	CUBE_EVENT_VOLUME,
	CUBE_EVENT_KEY_OFF,
	CUBE_EVENT_SLIDE,
	CUBE_EVENT_VIBRATO,
	CUBE_EVENT_PAN,
	CUBE_EVENT_TRANSPOSE,
	CUBE_EVENT_MARKER_A,
	CUBE_EVENT_MARKER_B,
	CUBE_EVENT_PLAY_ONCE_A,
	CUBE_EVENT_PLAY_ONCE_B,
	CUBE_EVENT_MARKER,
	CUBE_EVENT_JUMP_A,
	CUBE_EVENT_JUMP_B,
	CUBE_EVENT_BEGIN_LOOP,
	CUBE_EVENT_END_LOOP,
	CUBE_EVENT_END,
	CUBE_EVENT_CHAIN
} CubeEventType;

typedef struct CubeChannelEvent
{
	CubeEventType type;
	int value;
	int length;
	size_t index;
} CubeChannelEvent;

// Accepts output rates from 8000 through 384000 Hz. Returns NULL on failure.
CUBE_API CubeDriver* Cube_Create(uint32_t sample_rate);
CUBE_API void Cube_Destroy(CubeDriver* driver);

// Load outside the callback. Input buffers are copied or parsed before return.
// Replacing an active track or its banks stops playback.
// Pass the directory containing bank_mapping.yaml. Supports params/music/sfx subfolders and flat exports.
CUBE_API CubeResult Cube_LoadDirectory(CubeDriver* driver, const char* directory);
CUBE_API CubeResult Cube_LoadInstruments(CubeDriver* driver, const char* patches, size_t patches_size,
	const char* parameters, size_t parameters_size);
CUBE_API CubeResult Cube_LoadSamples(CubeDriver* driver, const char* directory, size_t directory_size,
	const uint8_t* bank0, size_t size0, const uint8_t* bank1, size_t size1);
// Fade-in parameters for music starts. Low nibble = initial level (15 = full).
// High nibble = ticks per increment divided by four (0 disables the ramp).
CUBE_API CubeResult Cube_SetFadeIn(CubeDriver* driver, uint8_t parameters);
CUBE_API int Cube_UsesSamples(const CubeDriver* driver, uint8_t command);
CUBE_API int Cube_IsPlaying(const CubeDriver* driver);
// Read a channel event relative to its currently playing event. Serialize with
// Cube_Render (or lock the host audio callback) while accessing a live driver.
CUBE_API int Cube_GetChannelEvent(const CubeDriver* driver, uint8_t channel, int offset,
	CubeChannelEvent* event);

// Detect the YAML type and load music (type 0) at 0x01 or SFX (type 1 or 2) at 0x41.
CUBE_API CubeResult Cube_LoadStandalone(CubeDriver* driver, const char* yaml,
	size_t size, CubeTrackInfo* info, uint8_t* type);

// Commands 0x01-0x40 select music, 0x41-0x7A select SFX.
CUBE_API CubeResult Cube_LoadTrack(CubeDriver* driver, uint8_t command, const char* yaml,
	size_t size, CubeTrackInfo* info);
CUBE_API CubeResult Cube_Command(CubeDriver* driver, uint8_t command, uint8_t parameter);

// Immediate register access. YM2612 bank is 0 or 1. PSG accepts latch and data bytes.
CUBE_API CubeResult Cube_WriteYM2612(CubeDriver* driver, uint8_t bank, uint8_t reg, uint8_t value);
CUBE_API CubeResult Cube_WritePSG(CubeDriver* driver, uint8_t value);

// Writes two interleaved signed 16-bit samples per frame. Serialize calls per driver.
CUBE_API CubeResult Cube_Render(CubeDriver* driver, int16_t* output, size_t frames);

#ifdef __cplusplus
}
#endif
#endif // _CUBE_DRIVER_H_
