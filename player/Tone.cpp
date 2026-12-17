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
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>

#ifdef _WIN32
#include <io.h>
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace
{
	constexpr int RATE = 48000;
	constexpr int FRAME_BYTES = 2 * sizeof(int16_t);
	constexpr int FADE = RATE / 100;
	constexpr int STAGE = RATE + RATE / 8;
	constexpr int END = 3 * STAGE;
	constexpr int TRACKER_INTERVAL = 100;
	constexpr int TRACKER_ROWS = 3;
	constexpr int TRACKER_WIDTH = 12;
	constexpr std::array<const char*, 10> CHANNEL_NAMES = {
		"FM1", "FM2", "FM3", "FM4", "FM5", "FM6/DAC", "PSG1", "PSG2", "PSG3", "PSG Noise"
	};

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
		uint64_t last_tracker = 0;
		bool tracker_visible = false;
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

	bool EnableTracker()
	{
#ifdef _WIN32
		if (!_isatty(_fileno(stdout))) return false;
		const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
		DWORD mode = 0;
		if (output == INVALID_HANDLE_VALUE || !GetConsoleMode(output, &mode)) return false;
		return SetConsoleMode(output, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
#else
		return isatty(STDOUT_FILENO) != 0;
#endif
	}

	std::string EventName(int channel, const CubeChannelEvent& event)
	{
		std::ostringstream text;
		switch (event.type)
		{
		case CUBE_EVENT_NOTE:
			if (channel == 5) text << "SMP " << std::hex << std::uppercase << std::setw(2) << std::setfill('0') << event.value + 1;
			else if (channel == 9) text << "NOI " << event.value;
			else
			{
				constexpr std::array<const char*, 12> note_names = {
					"C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-"
				};
				text << note_names[event.value % 12] << event.value / 12;
			}
			break;
		case CUBE_EVENT_REST: text << "REST"; break;
		case CUBE_EVENT_INSTRUMENT: text << "INS " << std::hex << std::uppercase << event.value; break;
		case CUBE_EVENT_VOLUME: text << "VOL " << (event.value & 15); break;
		case CUBE_EVENT_KEY_OFF: text << "OFF " << (event.value & 127); break;
		case CUBE_EVENT_SLIDE: text << "SLIDE " << event.value; break;
		case CUBE_EVENT_VIBRATO: text << "VIB " << std::hex << std::uppercase << event.value; break;
		case CUBE_EVENT_PAN: text << "PAN " << std::hex << std::uppercase << event.value; break;
		case CUBE_EVENT_TRANSPOSE: text << "TRANS " << std::hex << std::uppercase << event.value; break;
		case CUBE_EVENT_MARKER_A: text << "MARK A"; break;
		case CUBE_EVENT_MARKER_B: text << "MARK B"; break;
		case CUBE_EVENT_PLAY_ONCE_A: text << "ONCE A"; break;
		case CUBE_EVENT_PLAY_ONCE_B: text << "ONCE B"; break;
		case CUBE_EVENT_MARKER: text << "MARK"; break;
		case CUBE_EVENT_JUMP_A: text << "JUMP A"; break;
		case CUBE_EVENT_JUMP_B: text << "JUMP B"; break;
		case CUBE_EVENT_BEGIN_LOOP: text << "LOOP " << event.value; break;
		case CUBE_EVENT_END_LOOP: text << "REPEAT"; break;
		case CUBE_EVENT_END: text << "END"; break;
		case CUBE_EVENT_CHAIN: text << "CHAIN " << event.value; break;
		default: text << "?"; break;
		}
		if ((event.type == CUBE_EVENT_NOTE || event.type == CUBE_EVENT_REST) && event.length >= 0)
		{
			text << ':' << event.length;
		}
		return text.str();
	}

	void DrawGroup(std::ostringstream& screen, const char* title, int first, int last,
		const std::array<std::array<CubeChannelEvent, TRACKER_ROWS * 2 + 1>, 10>& events,
		const std::array<std::array<bool, TRACKER_ROWS * 2 + 1>, 10>& present)
	{
		screen << '\n' << title << '\n';
		for (int channel = first; channel < last; ++channel)
			screen << std::left << std::setw(TRACKER_WIDTH) << CHANNEL_NAMES[channel];
		screen << '\n';
		for (int row = 0; row < TRACKER_ROWS * 2 + 1; ++row)
		{
			for (int channel = first; channel < last; ++channel)
			{
				std::string cell;
				if (present[channel][row])
				{
					std::ostringstream value;
					value << std::uppercase << std::hex << std::setw(4) << std::setfill('0')
						<< (events[channel][row].index & 0xFFFF) << ' ' << EventName(channel, events[channel][row]);
					cell = value.str();
					if (cell.size() > TRACKER_WIDTH) cell.resize(TRACKER_WIDTH);
				}
				else cell = " ";
				if (row == TRACKER_ROWS && present[channel][row]) screen << "\033[7m";
				screen << std::left << std::setw(TRACKER_WIDTH) << cell << "\033[0m";
			}
			screen << '\n';
		}
	}

	void DrawTracker(Playback& state)
	{
		if (!state.track || !state.tracker_visible || SDL_GetTicks() - state.last_tracker < TRACKER_INTERVAL) return;
		state.last_tracker = SDL_GetTicks();
		std::array<std::array<CubeChannelEvent, TRACKER_ROWS * 2 + 1>, 10> events{};
		std::array<std::array<bool, TRACKER_ROWS * 2 + 1>, 10> present{};
		SDL_LockAudioStream(state.stream.get());
		for (int channel = 0; channel < 10; ++channel)
		{
			for (int row = 0; row < TRACKER_ROWS * 2 + 1; ++row)
			{
				present[channel][row] = Cube_GetChannelEvent(state.track, channel, row - TRACKER_ROWS,
					&events[channel][row]) != 0;
			}
		}
		SDL_UnlockAudioStream(state.stream.get());

		std::ostringstream screen;
		screen << "\033[H\033[J" << "Cube Audio Tracker  |  Ctrl+C or close window to stop\n";
		DrawGroup(screen, "YM2612", 0, 6, events, present);
		DrawGroup(screen, "PSG", 6, 10, events, present);
		screen << "\nCurrent event highlighted\n";
		std::cout << screen.str() << std::flush;
	}

	int Finish(int result)
	{
		if (playback && playback->tracker_visible) std::cout << "\033[0m\n" << std::flush;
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
	playback->tracker_visible = driver && EnableTracker();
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
		DrawTracker(*playback);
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
