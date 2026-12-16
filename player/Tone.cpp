#include "Tone.h"

#include <cube_audio_driver/Driver.h>
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <iostream>
#include <memory>

namespace
{
	constexpr int RATE = 48000;
	constexpr int FRAME_BYTES = 2 * sizeof(int16_t);
	constexpr int FADE = RATE / 100;
	constexpr int STAGE = RATE + RATE / 8;
	constexpr int END = 3 * STAGE;

	void StartTone(CubeDriver* driver, int stage)
	{
		Cube_Command(driver, CUBE_STOP, 0);
		if (stage != 1)
		{
			// PSG channel 1, period 254, about 440 Hz.
			for (auto value : {0x8E, 0x0F, 0x92})
			{
				Cube_WritePSG(driver, value);
			}
		}
		if (stage != 0)
		{
			// FM1, algorithm 7, one audible carrier routed to both speakers.
			auto write = [driver](uint8_t reg, uint8_t value)
			{
				Cube_WriteYM2612(driver, 0, reg, value);
			};
			for (int offset = 0; offset < 16; offset += 4)
			{
				write(0x30 + offset, 1);
				write(0x40 + offset, offset == 12 ? 14 : 127);
				write(0x50 + offset, 31);
			}
			write(0xB0, 7);
			write(0xB4, 0xC0);
			// A4 alone, E5 over the PSG's A4 for the final interval.
			write(0xA4, stage == 1 ? 0x24 : 0x26);
			write(0xA0, stage == 1 ? 0x3B : 0x57);
			write(0x28, 0xF0);
		}
	}

	struct Playback
	{
		std::unique_ptr<CubeDriver, decltype(&Cube_Destroy)> driver{nullptr, Cube_Destroy};
		CubeDriver* track = nullptr;
		int limit = 0;
		int position = 0;
		std::atomic<int> status{0};
		std::atomic<bool> progressed{false};
		uint64_t last_progress = 0;
		// Close the stream before destroying any state used by its callback.
		std::unique_ptr<SDL_AudioStream, decltype(&SDL_DestroyAudioStream)> stream{nullptr, SDL_DestroyAudioStream};

		static void SDLCALL Fill(void* userdata, SDL_AudioStream* stream, int needed, int)
		{
			auto& self = *static_cast<Playback*>(userdata);
			self.progressed = true;
			std::array<int16_t, 1024> buffer;
			if (self.track)
			{
				while (needed > 0)
				{
					if (!Cube_IsPlaying(self.track) || self.position == self.limit)
					{
						self.status = 1;
						return;
					}
					const int frames = std::min({self.limit - self.position, int(buffer.size() / 2),
						(needed + FRAME_BYTES - 1) / FRAME_BYTES});
					Cube_Render(self.track, buffer.data(), frames);
					if (!SDL_PutAudioStreamData(stream, buffer.data(), frames * FRAME_BYTES))
					{
						self.status = -1;
						return;
					}
					if (self.limit != INT_MAX) self.position += frames;
					needed -= frames * FRAME_BYTES;
				}
				return;
			}
			while (needed > 0 && self.position < END)
			{
				const int offset = self.position % STAGE;
				if (offset == 0)
				{
					StartTone(self.driver.get(), self.position / STAGE);
				}
				const int remaining = (offset < RATE ? RATE : STAGE) - offset;
				const int frames = std::min({remaining, int(buffer.size() / 2), (needed + FRAME_BYTES - 1) / FRAME_BYTES});
				if (offset < RATE)
				{
					Cube_Render(self.driver.get(), buffer.data(), frames);
					for (int i = 0; i < frames; ++i)
					{
						const int gain = std::min({FADE, offset + i, RATE - offset - i - 1});
						for (int side = 0; side < 2; ++side)
						{
							auto& sample = buffer[2 * i + side];
							sample = static_cast<int16_t>(sample * gain / FADE);
						}
					}
				}
				else
				{
					std::fill_n(buffer.begin(), frames * 2, 0);
				}
				if (!SDL_PutAudioStreamData(stream, buffer.data(), frames * FRAME_BYTES))
				{
					self.status = -1;
					return;
				}
				self.position += frames;
				needed -= frames * FRAME_BYTES;
			}
			if (self.position == END && needed > 0)
			{
				self.status = 1;
			}
		}
	};

	std::unique_ptr<Playback> playback;

	int Finish(int result)
	{
		playback.reset();
		SDL_Quit();
		return result;
	}

	int Poll()
	{
		const int status = playback->status.load();
		const auto now = SDL_GetTicks();
		if (playback->progressed.exchange(false)) playback->last_progress = now;
		if (status < 0 || (!status && now - playback->last_progress > 10000))
		{
			std::cerr << "SDL audio stream failed or timed out\n";
			return Finish(1);
		}
		return status ? Finish(0) : -1;
	}
}

int PlayTrack(CubeDriver* driver, int seconds)
{
	SDL_SetMainReady();
	if (!SDL_Init(SDL_INIT_AUDIO))
	{
		std::cerr << "Cannot initialise SDL audio: " << SDL_GetError() << '\n';
		return 1;
	}
	playback = std::make_unique<Playback>();
	playback->track = driver;
	playback->limit = seconds ? seconds * RATE : INT_MAX;
	if (!driver) playback->driver.reset(Cube_Create(RATE));
	if (!driver && !playback->driver)
	{
		std::cerr << "Cannot create audio driver\n";
		return Finish(1);
	}
	const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, RATE};
	playback->stream.reset(SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
		&spec, Playback::Fill, playback.get()));
	playback->last_progress = SDL_GetTicks();
	if (!playback->stream || !SDL_ResumeAudioStreamDevice(playback->stream.get()))
	{
		std::cerr << "Cannot start SDL playback: " << SDL_GetError() << '\n';
		return Finish(1);
	}
#ifndef __EMSCRIPTEN__
	const auto device = SDL_GetAudioStreamDevice(playback->stream.get());
	const char* name = SDL_GetAudioDeviceName(device);
	std::cout << "Default output: " << (name ? name : "unknown") << " (" << SDL_GetCurrentAudioDriver() << ")\n";
#endif
	if (!driver) std::cout << "PSG (440 Hz), YM2612 (440 Hz), then both (440 + 660 Hz)" << std::endl;
#ifdef __EMSCRIPTEN__
	emscripten_set_main_loop([] {
		const int result = Poll();
		if (result >= 0)
		{
			emscripten_cancel_main_loop();
			EM_ASM({ Module.toneFinished($0); }, result);
		}
	}, 30, false);
	return 0;
#else
	int result;
	do
	{
		// SDL turns console interrupts into quit events when the main thread pumps events.
		SDL_Event event;
		while (SDL_PollEvent(&event))
		{
			if (event.type == SDL_EVENT_QUIT) return Finish(0);
		}
		SDL_Delay(10);
		result = Poll();
	} while (result < 0);
	return result;
#endif
}

int PlayTone()
{
	return PlayTrack(nullptr, 0);
}

#ifdef __EMSCRIPTEN__
extern "C" EMSCRIPTEN_KEEPALIVE int StartDemo()
{
	return playback ? 1 : PlayTone();
}
#endif
