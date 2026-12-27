<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/logo/rakit-audio-wordmark-dark.svg">
  <img alt="Rakit Audio" src="docs/images/logo/rakit-audio-wordmark-light.svg" height="72">
</picture>

# Rakit Audio

Rakit Audio is a game audio library in C++23 with a stable C API. It gives a
mixer and data-driven sound events: a sound designer writes the events and the
mix in TOML files, and the game plays an event by name. A change to a TOML
file applies while the game runs (hot reload). The game can also play a sound
file by its path, with no event file.

> **Status: 0.4.0.** Milestone 1 (the sound test room) and milestone 2
> (interactive music) are done. Before 1.0, each minor version can break the
> API. See [CHANGELOG.md](CHANGELOG.md) for the changes in each release, and
> the specs of [milestone 1](docs/specs/m1-sound-test-room.md) and
> [milestone 2](docs/specs/m2-interactive-music.md).

## Documentation

- [Getting started](docs/getting-started.md): add the library to a CMake
  project, and play a first sound on the audio device.
- [Event files](docs/event-files.md): all keys of the sound events.
- [Mix files](docs/mix-files.md): buses, filters, reverb, ducking and
  snapshots.
- [C API guide](docs/c-api.md): each function of the headers, by topic.
- [Threads](docs/threads.md): the game thread, the audio thread and the
  stream interface.
- [Voice-over in more languages](docs/voice-over-languages.md).
- [Plug-ins](docs/plugins.md): own effects and sound file formats.
- [Decisions](docs/adr): the reasons for the design, one file for each
  decision.

The tests build and run the examples of these pages, and check that the
pages name each C function and each key of the files.

## Build

Needs CMake 3.28 or later, Ninja, and a C++23 compiler with `std::expected`
(MSVC 2022 17.3, GCC 13, Clang 19, Apple Clang 15, or later).

```sh
cmake --workflow --preset ci-sanitize     # Linux and macOS
cmake --workflow --preset ci-sanitize-msvc  # Windows, from a developer prompt
```

Other presets: `debug`, `release`, `sanitize`, `abi`. Use
`cmake --list-presets` to see all.

To run some test cases only, give a part of the name:

```sh
build/debug/tests/rakit_audio_capi_tests version
```

### Build options

Build options change the compiled library, but never the public headers or
the ABI ([docs/c-api-rules.md](docs/c-api-rules.md), section 10).
`rkau_get_build_options()` gives the options of a compiled library.

| Option | CMake option | Values |
| --- | --- | --- |
| `RKAU_VORBIS` | `RAKIT_AUDIO_VORBIS` | `1` (`ON`, default): the Ogg Vorbis decoder. `0` (`OFF`): no decoder; an Ogg Vorbis file is then a file of no known format, which a decoder plug-in can still decode. |
| `RKAU_MP3` | `RAKIT_AUDIO_MP3` | `1` (`ON`, default): the MP3 decoder. `0` (`OFF`): no decoder; an MP3 file is then a file of no known format, which a decoder plug-in can still decode. |
| `RKAU_SIMD` | `RAKIT_AUDIO_SIMD` | `1` (`ON`, default): the hot loops of the mixer and the decoders with SSE2 and AVX2 (x64) or NEON (ARM64) instructions, and in plain C++. The library takes the fastest ones that the processor has. `0` (`OFF`): only the plain C++ loops, which are slower. |

With CMake, set the CMake option, for example `-DRAKIT_AUDIO_VORBIS=OFF`.
With another build system, compile the source files of the library with a
user config file:
[config/rakit_audio_config_example.h](config/rakit_audio_config_example.h)
tells how, and
[tests/foreign_build/CMakeLists.txt](tests/foreign_build/CMakeLists.txt)
shows such a build.

## Hear sound: the SDL3 backend adapter

The library opens no audio device. The SDL3 backend adapter
`rakit_audio_sdl3` ([include/rakit_audio_sdl3.h](include/rakit_audio_sdl3.h))
plays a context on the default device of SDL3, and follows a change of the
default device (for example headphones). It needs SDL3 3.2 or later; the core
library does not depend on SDL3.

```c
SDL_Init(SDL_INIT_AUDIO);
uint32_t rate = 0, channels = 0;
rkau_sdl3_get_default_format(&rate, &channels);
/* make the context with this sample rate and channel count */
rkau_sdl3_device_open(context, rate, channels, &device);
/* each frame: rkau_context_update(context, dt) */
rkau_sdl3_device_close(device); /* before rkau_context_destroy */
```

The tiny sample plays sound events on keys 1, 2 and 3 (Esc quits):

```sh
cmake --preset samples          # RAKIT_AUDIO_BUILD_SDL3 and RAKIT_AUDIO_BUILD_SAMPLES
cmake --build --preset samples
build/samples/samples/tiny
```

It loads its files again when you save them: press 1, change `tiny.toml` next
to the program, and hear the hum change.

The sound test room ([samples/room](samples/room/README.md)) is a tour of all
parts of the library in one window, with on-screen controls from
[Rakit UI](https://github.com/rakithq/rakit-ui) and the debug data of the
context: streamed music with a pause snapshot, footsteps with surface and
speed parameters, a 3D source with Doppler, volume sliders for the player, a
hall reverb, dialog that ducks the music and shows subtitles from markers,
controls that play sound events, hot reload, and interactive music with a card
to play on the beat. The `samples` preset builds it too
(`RAKIT_AUDIO_BUILD_ROOM`, which downloads Rakit UI):

```sh
build/samples/samples/room/room
```

Set `SDL3_DIR` or `SDL3_ROOT` when CMake cannot find SDL3. On Windows, the
build copies `SDL3.dll` next to the sample.

## Hot reload

Tell the context which file changed, and the sounds that play go on with the
new values. The watch of the desktop helpers
([include/rakit_audio_desktop.h](include/rakit_audio_desktop.h)) is an
optional way to find the changed files:

```c
/* in place of the interface of rkau_desktop_files, in rkau_context_desc.files */
rkau_desktop_watch_create(files, &watch);
rkau_desktop_watch_get_interface(watch, &desc.files);
/* each frame, before rkau_context_update */
while (rkau_desktop_watch_poll(watch, &path, &length) == RKAU_OK && path != NULL) {
    rkau_file_changed(context, path, length);
}
```

A file with an error changes nothing, and the diagnostics callback gets its
errors. See [docs/adr/0017-hot-reload.md](docs/adr/0017-hot-reload.md).

## Plug-ins

Add own sound processing on a bus, and own sound file formats, with effect
and decoder plug-ins. See [docs/plugins.md](docs/plugins.md), with an example
of each.

## Code style

Read [docs/coding-conventions.md](docs/coding-conventions.md). To check the
format and run clang-tidy with the same tool versions as CI:

```sh
python3 -m venv .venv
.venv/bin/pip install -r scripts/tools-requirements.txt
export PATH="$PWD/.venv/bin:$PATH"
scripts/check-format.sh
CC=clang CXX=clang++ cmake --preset ci-sanitize -B build/clang
cmake --build build/clang
scripts/run-clang-tidy.sh build/clang
```

## Benchmarks

The C API benchmarks and the CI compare with the base commit and the last
release are in [docs/benchmarks.md](docs/benchmarks.md).

## ABI check

```sh
sh scripts/abi-check.sh develop
sh scripts/abi-check.sh --options
```

It needs Linux, Python 3, and `abidiff` and `abidw` (package
`abigail-tools`). The second command checks that the build options do not
change the ABI. See [docs/c-api-rules.md](docs/c-api-rules.md), sections 9
and 10.

## Releases

Each release has a tag `vX.Y.Z` on `main`. The steps to make a release are in
[docs/releasing.md](docs/releasing.md).

## License

zlib. See [LICENSE](LICENSE).
