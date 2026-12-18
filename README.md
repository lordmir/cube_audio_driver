# Cube Audio Driver

Cube Audio Driver plays Landstalker music and sound effects through emulated
YM2612 and PSG chips. The C++20 library exposes a [C interface](cube_audio_driver/include/cube_audio_driver/Driver.h)
for Windows DLLs, Linux shared libraries and static WebAssembly builds.
**Your application pulls stereo PCM from the driver.** It owns the audio
device and decides when to render. The driver has no SDL dependency.

[DLL interface](#dll-interface) · [Commands](#driver-commands) · [Error codes](#error-codes) ·
[Test data](#test-data) · [Player](#play-music) · [Build](#build)

## DLL interface

### Link the library

For a Visual Studio project using the [Release build](#windows-with-msvc),
add `cube_audio_driver/include` to the compiler's include directories.
Link `build/vs2022/Release/cube_audio_driver.lib` and put
`cube_audio_driver.dll` beside your executable. Use the matching architecture
and configuration. Windows Debug builds append `d` to the library name.

For CMake, place this repository at `external/cube_audio_driver` and link
the target after declaring your application target.

```cmake
add_subdirectory(external/cube_audio_driver)
target_link_libraries(my_game PRIVATE cube_audio_driver)
```

The target supplies the include path. The player and tests default to off
when included this way. Set `CUBE_AUDIO_BUILD_SHARED=OFF` for a static
native library. CMake propagates `CUBE_AUDIO_STATIC` to consumers of the
static target. When linking a static archive manually, define that macro
and link yaml-cpp and the C++ runtime. Leave `COMPILEDLL` to the DLL build.

### Render your first second of music

This complete C example loads the sample bank and writes one second of
48 kHz stereo audio to `preview.pcm` in the working directory. Run it from
the repository root so the relative asset path resolves. The output is raw
signed 16-bit PCM without a WAV header.

```c
#include <cube_audio_driver/Driver.h>
#include <stdio.h>

int main(void)
{
    CubeDriver* driver = Cube_Create(48000);
    if (!driver) return 1;

    CubeResult result = Cube_LoadDirectory(driver, "assets/audio");
    if (result == CUBE_OK)
        result = Cube_Command(driver, CUBE_PLAY_FIRST_TRACK, 0);
    if (result != CUBE_OK)
    {
        fprintf(stderr, "Cannot start music (CubeResult %d)\n", (int)result);
        Cube_Destroy(driver);
        return 1;
    }

    FILE* file = fopen("preview.pcm", "wb");
    if (!file)
    {
        Cube_Destroy(driver);
        return 1;
    }

    int16_t pcm[480 * 2];
    int failed = 0;
    for (int block = 0; block < 100; ++block)
    {
        if (Cube_Render(driver, pcm, 480) != CUBE_OK ||
            fwrite(pcm, sizeof pcm, 1, file) != 1)
        {
            failed = 1;
            break;
        }
    }
    if (fclose(file) != 0) failed = 1;
    Cube_Destroy(driver);
    return failed;
}
```

To build this example on Linux, save it as `preview.c` in the repository
root and run these commands after the [Linux build](#linux-with-gcc).

```sh
gcc -std=c11 -Icube_audio_driver/include preview.c -Lbuild/linux -lcube_audio_driver -Wl,-rpath,'$ORIGIN' -o build/linux/preview
./build/linux/preview
```

### Lifetime and audio callbacks

| Call | Contract |
|---|---|
| `Cube_Create(sample_rate)` | Returns an opaque `CubeDriver*` with independent chip and sequencer state. Accepts 8,000–384,000 Hz inclusive. Returns `NULL` for an invalid rate or creation failure. |
| `Cube_Render(driver, output, frames)` | Advances time and fills the caller's buffer with interleaved, native-endian `int16_t` samples in left, right order. Returns a `CubeResult`. |
| `Cube_IsPlaying(driver)` | Returns 1 while any music or SFX channel is active, while a DAC sample plays on after its channel ended, and while muted (`CUBE_MUTE`) music waits to resume. Returns 0 for an idle or null driver. Release tails and direct register tones can sound while this returns 0. |
| `Cube_Destroy(driver)` | Releases the handle and all loaded assets. Passing `NULL` is safe. |

**One frame is two samples, or four bytes.** For example, a 2,048-byte
buffer holds 512 frames. Provide a non-null output pointer with space for
`2 * frames` samples. Rendering overwrites the buffer. Mix the result with
other game audio in your application.

Serialize all calls on the same handle, including queries. Load assets before
starting audio. For live commands, queue requests from the game thread and
apply them on the audio thread between render calls. Split a render block
at the desired frame if a command must take effect partway through it.
Stop callbacks before destroying the handle.

The [SDL3 player](player/Tone.cpp) opens a stereo stream using
`SDL_AUDIO_S16` at the driver's rate. Its callback converts the requested
byte count to frames, calls `Cube_Render`, and passes the resulting bytes to
`SDL_PutAudioStreamData`. SDL handles device conversion.

### Load a directory

Call `Cube_LoadDirectory(driver, "assets/audio")` with the directory
containing [bank_mapping.yaml](assets/audio/bank_mapping.yaml). See the
[test data layout](#test-data) below. The path is a null-terminated string.

- The loader reads the instrument tables and all available mapped tracks.
  It skips missing track files. At least one mapped track must exist.
- With both PCM banks absent, sampled notes are silent. If either bank
  is present, supply both banks and `samples.yaml`.
- Success stops playback and replaces all previous slots and banks.
  Loading alone does not start playback. Use `Cube_Command` to start a slot.

Directory loading resets the chips, as do the buffer loaders below while
something plays. A reset changes nothing on a driver that hasn't played yet,
so the same commands give the same output whichever way the assets were loaded.

### Load assets from memory

Use these calls for packed game resources or WebAssembly buffers. The four loaders
return a `CubeResult`. Pass the file contents and their **byte lengths**.
YAML buffers need no trailing null. The driver parses or copies the data
before returning, so you can release the input buffers immediately.

| Call | Inputs and behavior |
|---|---|
| `Cube_LoadInstruments(driver, patches, patches_size, parameters, parameters_size)` | Pass `instruments.yaml` first and `instrument_params.yaml` second. Required before starting any sequenced track or effect. |
| `Cube_LoadSamples(driver, directory, directory_size, bank0, size0, bank1, size1)` | Here `directory` is the YAML **contents** of `samples.yaml`. Pass the two raw PCM buffers as `const uint8_t*` in bank order. Omit this call if samples are unnecessary. |
| `Cube_LoadTrack(driver, command, yaml, size, &info)` | Register music at an explicit command from `0x01` to `0x40` or an effect from `0x41` to `0x7A`. Load chain destinations into their own slots. |
| `Cube_LoadStandalone(driver, yaml, size, &info, &type)` | Detect the export format. Music omits the YAML `type` field and loads at `0x01` with output type 0. Effects declare type 1 or 2 and load at `0x41`. A later standalone load in the same category replaces that slot. |
| `Cube_UsesSamples(driver, command)` | An integer query returning 1 if the slot contains DAC note events, even when PCM data is missing. Returns 0 for a null driver, an empty slot or a track without samples. |

Both track loaders require a writable `CubeTrackInfo*`. Its fields are
`uint8_t tempo` (raw Timer B tempo byte, default 200), `uint8_t channels`
(number of channel entries, including empty ones), and
`uint16_t autofade_frames` (sequencer ticks until fade-out, 0 disables it).
`Cube_LoadStandalone` also requires a writable `uint8_t*` for the type.

Failed loads leave the existing data intact. Replacing a bank during
sequenced playback or replacing a slot still in use stops playback.

## Driver commands

`Cube_Command(driver, command, parameter)` returns a `CubeResult`.
Both arguments after the handle are bytes. Pass zero for the parameter
unless setting the level. Playback and fades progress as you render.
As the original driver's Timer B does, the sequencer's tick clock runs from
creation, before any command, at the tempo of the boot track (`0x20`, the
silent track in the game; 200 without one) until a music command sets another.
Effects keep the running tempo. A fade-out sent before any music still runs out.

| Command | Constant | Effect |
|---|---|---|
| `0x01–0x40` | `CUBE_PLAY_FIRST_TRACK` + slot | Start music, replacing current music. A playing type 2 effect plays on and keeps its channels until it ends, but loses a DAC sample in progress and is panned centre, as in the original driver. As there, the new track's channels start with the instrument, key-off point, note length and vibrato the last track left them, and its first tick comes when the running tempo's next would have, unless that one falls due while the track loads (about 11 ms): its tick is lost, and the first comes a period later. Add one to the zero-based music slot in the mapping. For example, slot `0x02` uses command `0x03`. |
| `0x41–0x7A` | `CUBE_PLAY_FIRST_SFX` + effect index | Trigger an effect. SFX mapping keys are already command bytes. Type 1 replaces populated channels. Type 2 overlays FM4, FM5 and the DAC while music advances, at its own volume whatever the music level and fade. |
| `0xF0` | `CUBE_SET_LEVEL` | Set the current music level from the parameter's low nibble. 15 is full level. A new music start restores the configured fade-in level. As in the original driver, the change (and each fade-in step) reloads FM4 and FM5 at their volume unscaled, until their next volume command, and below level 15 the music's DAC channel starts no sample. |
| `0xFD` | `CUBE_FADE_OUT` | Fade out the music over 12 steps of 19 sequencer ticks each, then stop it. A type 2 effect is not faded and plays on. |
| `0xFE` | `CUBE_STOP` | Stop the music. A type 2 effect plays on, but the DAC sample in progress stops, as in the original driver (a sample that a tick asked for and that hasn't started yet, which can only be after a mute, still starts). Nothing resets the chips: release tails, pans and the DAC's last level stay as they were, and the tempo clock runs on, so the stopped track's autofade still runs out (its fade-out then ends in another stop). Loaded assets remain available. Also ends a mute. |
| `0xFF` | `CUBE_MUTE` | Mute everything, effects included, and pause: nothing advances until the next command, which ends the mute (the instruments are reloaded, a tick that fell due meanwhile runs, and playback carries on) and then runs, as in the original driver. Any command ends it, even one the driver rejects, such as a missing slot. A second `CUBE_MUTE` only ends the mute. |

For example, with the sample directory loaded, call
`Cube_Command(driver, 0x01, 0)` to start music. After rendering some audio,
call `Cube_Command(driver, 0x41, 0)` to trigger Skeleton Talk. Use
`Cube_Command(driver, CUBE_SET_LEVEL, 10)` to reduce the level or
`Cube_Command(driver, CUBE_FADE_OUT, 0)` to finish with a fade.

`Cube_SetFadeIn(driver, parameters)` returns a `CubeResult` and sets the
packed fade-in byte for subsequent music starts. The low nibble is the
initial level. The high nibble multiplied by four gives the interval in
sequencer ticks between level increments. For example, `0x24` starts at
level 4 and increases every 8 ticks. The default `0x0F` starts at full
level with the ramp disabled.

## Error codes

Compare results against the `CubeResult` constants in the public header.
The handle constructor, destructor and two integer queries have separate
return conventions described above.

| Result | Meaning and recovery |
|---|---|
| `CUBE_OK` (0) | Operation succeeded. |
| `CUBE_INVALID_ARGUMENT` (1) | Check required pointers, slot range, command zero, YM bank or render size. |
| `CUBE_INVALID_TRACK` (2) | The track YAML is invalid or the requested command slot is unloaded. Check the export and mapping. |
| `CUBE_UNSUPPORTED` (3) | The command byte is outside the implemented command set. |
| `CUBE_OUT_OF_MEMORY` (4) | A loader could not allocate the required storage. |
| `CUBE_MISSING_BANK` (5) | A track is registered but the instrument bank has not been loaded. |
| `CUBE_INVALID_BANK` (6) | Check the directory, mapping, YAML tables, mapped files and PCM ranges. |

## Chip audio

The [vendored cores](third_party/README.md) use the NTSC Mega Drive clock.
Each driver has its own YM2612 and PSG. Output rates from 8000 to 384000 Hz
are supported. FM runs at its native rate with linear interpolation. The
mono PSG signal is mixed into both channels. A 15 Hz DC blocker removes
the chips' output bias before clipping to signed 16-bit stereo.

Direct register writes return a `CubeResult` and require no loaded bank.
`Cube_WritePSG(driver, value)` accepts one latch or data byte per call.
The sequencer and register functions share the same chips, so later
sequencer writes can override manual settings.

This example generates 100 ms of a roughly 440 Hz PSG tone into memory.

```c
#include <cube_audio_driver/Driver.h>

int tone(int16_t output[9600])
{
    CubeDriver* driver = Cube_Create(48000);
    if (!driver) return 1;
    Cube_WritePSG(driver, 0x8E);
    Cube_WritePSG(driver, 0x0F);
    Cube_WritePSG(driver, 0x90);
    CubeResult result = Cube_Render(driver, output, 4800);
    Cube_Destroy(driver);
    return result != CUBE_OK;
}
```

Use `Cube_WriteYM2612(driver, bank, reg, value)` for immediate FM writes.
Bank 0 addresses channels 1–3 and global registers, including DAC data and
enable. Bank 1 addresses channels 4–6. Render up to the next event before
issuing its writes. See [SoundChipsTest.cpp](tests/SoundChipsTest.cpp) for
a complete FM patch and key-on sequence.

No command resets the chips. `CUBE_STOP` and the end of a track key FM1–FM5
off (reloading their sequenced instrument at volume 0 once instruments are
loaded) and silence the PSG, but a direct FM6 tone or DAC level stays until
you write over it.

## Emulation notes

The sequencer uses the NTSC Timer B period, instrument carrier masks, PSG
envelopes and pitch-effect tables. It supports inherited lengths, key-off,
slides, vibrato, transpose, panning, PSG tempo changes, markers, one-shot
sections, counted loops, chaining and automatic fades. Raw ROM address
jumps have no YAML address map and are rejected. SFX restoration and
chip output have not been verified against a hardware recording.

Against the game's own Z80 driver, run in an emulator on the same commands,
the sequencer writes the same registers at the same ticks and at the same
times, effects, fades, level changes, mutes and tempo changes included. These
differences remain, by design:

- **DAC streaming.** PCM timing approximates the Z80 delay loop (214 cycles a
  byte at delay 1, against 216) and does not pause while a tick runs: the Z80
  streams nothing for the 3,000 to 20,000 cycles a tick takes. A sample cut by
  a later note or a stop therefore ends at a slightly different byte, and the
  DAC holds a different last level until the next sample.
- **`CUBE_SET_LEVEL` is atomic.** The level takes effect when the command
  runs. The Z80 driver takes the level from a byte (`1FFDh`) the 68k writes
  before the command, and its PSG channels read that byte on every tick, so a
  tick between the two writes already plays at the new level on the PSG.
  (Landstalker itself never sends `F0h`.)
- **No song data on the DAC.** After `F0h`, and after a mute that `F0h`,
  `FDh` or a second `FFh` ends with no tick due, the Z80 driver leaves its
  bank window on the song data (`Update_YM_InstrumentsLevels` ends in
  `LoadMusicBank`): a DAC sample in progress streams song bytes, a burst of
  noise, until the next tick. The sequencer has no song bytes and plays the
  sample on.
- **Commands take no time.** A command runs between two ticks, at once. The
  Z80 driver takes a command that comes during a tick after that tick, so a
  stop then lets the sample that tick asked for start. Its commands also take
  time, and two of them lose a tick that falls due meanwhile: a track start
  (11 ms) and the end of a mute (10 ms to reload the instruments, then the tick
  that fell due). The sequencer models both from their measured lengths, the
  second with an estimate of that tick's length, so a tick falling due within
  a millisecond or so of the cut-off can still be kept where the Z80 loses it,
  or the other way round. Other commands only hold back a tick falling due
  while they run, by up to 9 ms, rather than lose it (but for one that ends a
  mute on the tick that ends a fade, which the sequencer doesn't model).

## Test data

```text
assets/audio/
  bank_mapping.yaml
  params/
    instruments.yaml
    instrument_params.yaml
    samples.yaml
    pcmbank0.bin
    pcmbank1.bin
  music/       music00.yaml, music01.yaml, …
  sfx/         sfx01.yaml, sfx02.yaml, …
```

Pass `assets/audio` to `Cube_LoadDirectory` or the player's `--bank` option.
Bank entries use the original export names without directory prefixes.
For a single file the player looks for the instrument and sample data
in the sibling `params` folder. Flat exports with all files in the same
directory still work. From the repository root, you can also use bare
filenames such as `music00.yaml` or `sfx01.yaml` and `--bank .`.

## Play music

Build the project using the instructions below. From the repository root,
play a track on the default audio device with one of these commands.

```sh
./build/linux/cube_player --play assets/audio/music/music00.yaml
```

```powershell
.\build\vs2022\Release\cube_player.exe --play assets\audio\music\music00.yaml
```

Most tracks loop. Press Ctrl+C to exit or supply a duration in seconds.
Missing PCM banks leave the DAC silent. The player prints a warning for affected tracks.
When output is a terminal, playback shows a live tracker with one column per
channel; the highlighted row is the current event. Redirecting output disables
the tracker display.

```sh
./build/linux/cube_player --play assets/audio/music/music00.yaml 30
./build/linux/cube_player --bank assets/audio 01 30
./build/linux/cube_player --render assets/audio/music/music00.yaml build/preview.wav 15
node build/wasm/cube_player.js --render assets/audio/music/music00.yaml build/web.wav 15
```

`--bank` takes a directory and a hexadecimal driver command. It loads
available entries in `bank_mapping.yaml`, including destinations for
chained commands. For example, `01` selects music slot 0 and `41` selects
the first SFX if exported. WAV export writes the requested duration at 48 kHz, padding with
silence if the track ends early. Durations are whole seconds from 1 to 3600.

## Play sound effects

The player recognizes SFX by the YAML `type` field. Both `--play` and
`--sfx` play a standalone effect and exit when it ends. The latter requires
an effect file. Inspection and WAV export also detect both effect types.

```sh
./build/linux/cube_player --play assets/audio/sfx/sfx01.yaml
./build/linux/cube_player --sfx assets/audio/sfx/sfx02.yaml
./build/linux/cube_player --inspect assets/audio/sfx/sfx01.yaml
./build/linux/cube_player --play assets/audio/music/music00.yaml 5 --sfx assets/audio/sfx/sfx01.yaml
./build/linux/cube_player --render assets/audio/music/music00.yaml build/mix.wav 5 --sfx assets/audio/sfx/sfx02.yaml
```

A trailing `--sfx` triggers the effect once at the start of the music.
Both files use the instrument and sample banks selected for the music.
Type 1 replaces the channels it uses. Type 2 temporarily takes over
the specified FM4, FM5 or DAC channels while the music advances.

## Listen to the test tones

After building, run the command for your platform.

- Linux — `./build/linux/cube_player --tone`
- Windows — `.\build\vs2022\Release\cube_player.exe --tone`
- WebAssembly — run `python3 -m http.server 8000 --directory build/wasm`,
  open [the demo](http://localhost:8000/cube_tone.html) and select **Play tones**.

The test plays a 440 Hz PSG square wave, a 440 Hz YM2612 sine wave, then
the PSG at 440 Hz with the YM2612 at approximately 660 Hz. Each section
lasts one second with a short fade and a pause. The native player exits
automatically. No YAML or sample files are needed.

The native player opens the system's default playback device and prints
the device name and SDL audio backend. SDL converts the driver's 48 kHz
stereo PCM to the device format. Automated playback tests use the dummy audio backend.

The driver library has no SDL dependency. The native test player loads SDL3
as a separate shared library. Keep `SDL3.dll` on Windows or `libSDL3.so.0`
on Linux alongside the player when copying the build. The browser demo
links SDL3 statically into its own WebAssembly module.

## Build

Use CMake 3.28 or newer and Git. The default build fetches yaml-cpp
and SDL3 at the revisions used by liblandstalker and landstalker_engine.
For an offline build, set `-DFETCHCONTENT_SOURCE_DIR_YAML-CPP=/path/to/yaml-cpp`
and `-DFETCHCONTENT_SOURCE_DIR_SDL3=/path/to/SDL` at configure time, or use
`-DINSTALL_DEPS=OFF` with installed CMake packages. SDL3 is only required
when building the player. Set `-DCUBE_AUDIO_BUILD_PLAYER=OFF` to omit it.

### Windows with MSVC

Run from the repository root. The first command generates
`build/vs2022/cube_audio_driver.sln` for Visual Studio 2022.

```powershell
cmake --preset vs2022
cmake --build --preset vs2022
ctest --test-dir build/vs2022 -C Release --output-on-failure
.\build\vs2022\Release\cube_player.exe --inspect assets\audio\music\music00.yaml
```

### Linux with GCC

Install audio development headers before configuring SDL3. On Ubuntu,
use `sudo apt install libasound2-dev libpulse-dev`.

```sh
cmake --preset linux -DCMAKE_BUILD_TYPE=Release
cmake --build --preset linux -j4
ctest --test-dir build/linux --output-on-failure
./build/linux/cube_player --inspect assets/audio/music/music00.yaml
```

### WebAssembly

Activate the Emscripten SDK first. The CLI uses Node's filesystem to
inspect tracks and render WAV files. The browser demo plays test tones.
The static library has no Node dependency.

```sh
emcmake cmake -S . -B build/wasm
cmake --build build/wasm -j4
ctest --test-dir build/wasm --output-on-failure
node build/wasm/cube_player.js --inspect assets/audio/music/music00.yaml
```

## Continuous integration

[Build and test](.github/workflows/build.yml) runs Release builds for Windows
MSVC x64, Linux GCC and WebAssembly on pushes, pull requests and manual runs.
Each successful job uploads a tar archive with the library, public headers
and player. The WebAssembly archive includes the static yaml-cpp dependency.
