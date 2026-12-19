# Spec: Rakit Audio milestone 1 — sound test room

Status: ready

## Problem Statement

A developer who writes a C++ game engine needs game audio: sound effects, music, dialog, 3D sound and a mix that a sound designer can tune. The options today do not fit well:

- Open mixer libraries (miniaudio, SoLoud) play and mix sounds, but all sound logic is game code. A change to a footstep sound (more variants, a different pitch range, a quieter bus) needs a code change and a rebuild.
- Audio middleware (FMOD, Wwise) gives data-driven sound events and a mix that sound designers own, but it is closed source, binary only, and paid above a budget limit.
- OpenAL Soft gives a 3D API, but its LGPL licence is hard for static links and consoles, and it has no sound events.

Sound designers know how to describe a sound event: which files, how much random pitch, which bus, how a parameter changes the volume. They cannot do this in a native engine without middleware. Engine developers want a small library with no global state, no own threads, their own allocator and files, their own audio device, and a stable C API that other languages can bind.

## Solution

Rakit Audio milestone 1 delivers a C++23 library with a stable C API. A sound designer writes sound events and the mix (buses, effects, ducking, snapshots) in TOML files. The engine loads them, plays events by id, sets game parameters and the listener, and calls `rkau_context_update` once per frame on the game thread. The host audio callback calls `rkau_context_render`, which fills a buffer of float frames. The library opens no audio device: the host gives the device, or uses the free SDL3 backend adapter.

The proof is a sample program, the sound test room: streamed menu music with a pause snapshot, footsteps with surface and speed parameters, a 3D source that moves around the listener, a hall reverb, dialog that ducks the music and shows subtitles from markers, and hot reload of the TOML files while it runs. Its on-screen controls use Rakit UI v0.1.0 (only the sample uses Rakit UI; the library does not).

## User Stories

### Sound designer: sound events

1. As a sound designer, I want to define a sound event in a TOML file, so that I can change game sound with no code change.
2. As a sound designer, I want to put many events in one file and use many files, so that I can group events by game area.
3. As a sound designer, I want an event to have a list of sound file variants, so that a repeated sound does not sound the same each time.
4. As a sound designer, I want to choose how a variant is picked (random, random with no repeat, sequence), so that I control the pattern.
5. As a sound designer, I want a random volume range in dB and a random pitch range in semitones per event, so that each play sounds a little different.
6. As a sound designer, I want to set the bus of an event, so that the event goes into the correct part of the mix.
7. As a sound designer, I want to set a priority per event, so that important sounds win when there are too many sounds.
8. As a sound designer, I want to set a maximum number of instances per event, so that 50 footsteps at the same time do not fill the mix.
9. As a sound designer, I want to choose what happens at the instance limit (do not start the new one, or stop the oldest or quietest), so that the result fits the sound.
10. As a sound designer, I want to set the 3D settings of an event (2D or 3D, min and max distance, attenuation curve, cone, Doppler amount), so that the event sounds correct in the world.
11. As a sound designer, I want to mark an event as a loop, so that ambience and engine sounds play until the game stops them.
12. As a sound designer, I want to set a fade-in and a fade-out time, so that sounds do not start or stop with a click.
13. As a sound designer, I want to set the load mode of a sound file (compressed, decoded, stream), so that I balance memory and CPU.

### Sound designer: game parameters

14. As a sound designer, I want to declare game parameters on an event (a number range, or a list of named values), so that the game can drive the sound.
15. As a sound designer, I want a curve that maps a number parameter to volume, pitch, low-pass or high-pass, so that, for example, a car engine sounds faster.
16. As a sound designer, I want a named-value parameter to pick a sound set, so that footsteps on stone and on grass use different files.
17. As a sound designer, I want a parameter change to move smoothly, so that a fast change does not click.
18. As a sound designer, I want a default value for each parameter, so that an event plays correctly when the game sets nothing.

### Sound designer: the mix

19. As a sound designer, I want to define a bus tree in a mix TOML file, so that I control groups of sounds (music, SFX, dialog) together.
20. As a sound designer, I want a volume per bus, so that I can balance the groups.
21. As a sound designer, I want low-pass and high-pass filters on a bus, so that I can muffle or thin out a group.
22. As a sound designer, I want a limiter on the master bus, so that many loud sounds do not clip.
23. As a sound designer, I want a reverb effect on a bus and sends from other buses to it, so that rooms, halls and caves sound real.
24. As a sound designer, I want ducking rules (when bus A plays, bus B goes quieter by N dB with attack and release times), so that dialog is clear over music.
25. As a sound designer, I want named snapshots (bus volumes and effect values with a fade time), so that a pause menu or an underwater mix is data, not code.
26. As a sound designer, I want more than one snapshot to be on at a time with a clear order, so that "pause" and "underwater" can combine.

### Sound designer: tools

27. As a sound designer, I want the game to reload my TOML files when I save them, so that I can tune sound while the game runs.
28. As a sound designer, I want value changes (volume, pitch range, curves, bus, effect values, snapshots) to apply at once to sounds that play now, so that I hear a looping sound change with no restart.
29. As a sound designer, I want a changed sound file to apply at the next play, so that a playing stream does not break.
30. As a sound designer, I want the old data to stay active when my new file has an error, so that a mistake does not stop the game's sound.
31. As a sound designer, I want a clear error with file, line and column, so that I can fix a mistake fast.
32. As a sound designer, I want a warning for an unknown key or a missing sound file, so that I can find typos.

### Engine developer: integration

33. As an engine developer, I want to make a context with a description struct (sample rate, channel count, voice limits, allocator, files, callbacks), so that I control all settings in one place.
34. As an engine developer, I want no global state, so that I can make more than one context.
35. As an engine developer, I want to give my own allocator, so that the library uses my memory system and budgets.
36. As an engine developer, I want all pools to have a fixed size from the description, so that memory use is known at start.
37. As an engine developer, I want to give a file interface, so that the library reads TOML files, sound files and streams from my package system.
38. As an engine developer, I want stream reads to go through my file interface on a thread that I choose, so that the library makes no threads.
39. As an engine developer, I want to call `rkau_context_render` from my audio callback to fill N float frames, so that I keep my own audio device code.
40. As an engine developer, I want a free SDL3 audio backend adapter, so that I hear sound in minutes.
41. As an engine developer, I want the SDL3 adapter to follow a change of the default device (for example headphones), so that the player does not lose sound.
42. As an engine developer, I want stereo, 5.1 and 7.1 output, so that the library fits the player's speakers.
43. As an engine developer, I want to call `rkau_context_update(dt)` once per frame on the game thread, so that event logic runs at a known time.
44. As an engine developer, I want API calls on the game thread never to block the audio thread, so that the sound does not drop out when the game is slow.
45. As an engine developer, I want to render offline into a buffer or a WAV file, so that I can test sound and make tools.

### Engine developer: playing sounds

46. As an engine developer, I want to look up an event id and a parameter id once by name, so that the frame loop does no string work.
47. As an engine developer, I want `rkau_event_play` to return a handle, so that I can change or stop that sound later.
48. As an engine developer, I want to ignore the handle (fire and forget), so that one-shot sounds need no bookkeeping.
49. As an engine developer, I want a handle to a sound that ended to give an error code and do nothing, so that a stale handle never crashes.
50. As an engine developer, I want to set a parameter, the volume, the position, the velocity and the orientation of an instance, so that the sound follows the game object.
51. As an engine developer, I want to stop an instance with a fade time, so that it ends smoothly.
52. As an engine developer, I want to pause and resume a bus, so that I can pause game sound but keep menu sound.
53. As an engine developer, I want to set the listener position, orientation and velocity, so that 3D sound follows the camera.
54. As an engine developer, I want to turn snapshots on and off by name, so that the game state changes the mix.
55. As an engine developer, I want to ask for the state of an instance (playing, virtual, stopping, ended), so that I can check it when I need to.
56. As an engine developer, I want "ended" and "marker reached" notifications on the game thread through a callback in `rkau_context_update`, so that I can show subtitles and sync gameplay with no code on the audio thread.
57. As an engine developer, I want voice-over in more languages through my file interface (it maps a path to a language folder), so that I need no extra API. The docs show this pattern.

### Engine developer: errors, debug and stability

58. As an engine developer, I want every function that can fail to return a result code, so that I can handle errors with no exceptions.
59. As an engine developer, I want errors and warnings through a host callback with file, line, column and message, so that I can show them in my tools.
60. As an engine developer, I want a debug header with the voice list, bus levels, CPU time per render block and memory per pool, so that I can find why a sound does not play.
61. As an engine developer, I want a decoder plug-in interface, so that I can add a codec, for example a console hardware codec.
62. As an engine developer, I want an effect plug-in interface with the same no-allocation rules, so that I can add my own DSP.
63. As an engine developer, I want a C API with opaque handles, POD structs with a size field and a version check, so that my code keeps working with new library versions.
64. As an engine developer, I want the library to build with exceptions and RTTI turned off, so that it fits console build rules.

### Engine developer: performance

65. As an engine developer, I want 128 playing voices (Vorbis, 3D, one filter each) to mix in less than 0.5 ms per 512-frame block at 48 kHz, so that audio does not take my CPU budget.
66. As an engine developer, I want up to 1,024 more virtual voices that keep their time and make no sound until they are loud enough, so that a big fight does not cut off important sounds.
67. As an engine developer, I want zero allocations on the audio thread at all times, so that the audio thread never waits for the allocator.
68. As an engine developer, I want zero allocations on the game thread when nothing changes, so that a quiet scene costs nothing.

### Library maintainer

69. As a maintainer, I want CI on Windows (MSVC), Linux (GCC and Clang) and macOS (Apple Clang) with sanitizers, so that the library works on all three desktops.
70. As a maintainer, I want golden WAV tests with a small tolerance, so that a change to the mix sound is found at once.
71. As a maintainer, I want an ABI check of the C API, benchmarks with a 10% gate, and the family files check in CI, so that I do not break users or slow the library by mistake.
72. As a maintainer, I want each finished feature to have a demo (an MP4 with a moving waveform and a waveform and spectrogram image next to a reference), so that the result can be heard and seen.

## Implementation Decisions

- **Language and build:** C++23, CMake 3.28 or later with presets, made from `rakithq/rakit-template` with `init-library.sh audio rkau Audio`. Builds with exceptions and RTTI off. No OS calls in the core. Family files stay the same as in the template (ADR 0004 of the template).
- **Repository:** `rakithq/rakit-audio`, zlib licence. Rakit Audio shares no code with Rakit UI. Only the sample uses Rakit UI v0.1.0, as an external dependency of the sample.
- **Modules:**
  - **Core** (`rakit::audio`): context, command queue, instance and voice pools, event logic (variant pick, random values, parameters, curves, instance limits, priority, virtual voices), mixer (float32, bus tree, sends), 3D panner, built-in effects (gain, low-pass and high-pass filter, limiter, reverb, ducking), snapshots, notification queue. Depends only on the non-allocating C++ standard library headers of the coding conventions, plus `<cmath>` (non-allocating math functions only) and `<atomic>` (lock-free types only, checked with `is_always_lock_free`). This adds to section 3.2 of the coding conventions in this repository, with an ADR.
  - **Data** (`rakit::audio::data`): an own small TOML parser on the host allocator, and the readers that turn event files and the mix file into runtime data, with errors that carry file, line and column.
  - **Decoders** (`rakit::audio::codec`): WAV (PCM 16-bit, 24-bit, 32-bit float; IMA ADPCM) with cue point markers, and Ogg Vorbis. The decoder plug-in interface has one shape for all load modes, which the shapes of the built-in decoders map to (docs/adr/0018-decoder-and-effect-plug-ins.md).
  - **C API** (header `rakit_audio.h`, prefix `rkau_`): the stable contract.
  - **Debug header** (`rakit_audio_debug.h`): voice list, bus levels, CPU time per render block, memory per pool. Same core library, weaker stability promise (as in Rakit UI).
  - **SDL3 backend adapter** (separate small library `rakit_audio_sdl3`): binds `rkau_context_render` to an SDL3 audio stream opened on the default device, so that SDL3 moves the stream when the default device changes (for example headphones).
  - **Desktop helpers** (optional): a default desktop file interface with a file change watch for hot reload, and a WAV file writer for offline renders. The only module that makes OS calls.
  - **Sample**: the sound test room.
- **Threads (two thread roles):** the library makes no threads. A context has two thread roles, which changes rule 7.3 of the C API rules in this repository ("one thread uses a context at a time"), with an ADR:
  - **Game thread:** all functions, except the two below, from one thread at a time.
  - **Audio thread:** only `rkau_context_render`, from one other thread at a time. It can run at the same time as game thread calls.
  - **Any thread:** only `rkau_stream_read_complete`, which the host calls when an asynchronous stream read is done. It only sets one atomic value.
  - **Shared state:** all of it is fixed-size and lock-free: the command queue (single producer, single consumer, game to audio), the marker notification queue (audio to game), one "finished" flag per voice slot, one ring of stream blocks per active stream, and a debug data block that the audio thread writes and the game thread reads.
  - **Streams:** `rkau_context_update` asks the host file interface for the next block of each stream with an asynchronous read into a library-owned block. The host reads on any thread and calls `rkau_stream_read_complete`. The mixer uses only completed blocks. The library asks early enough (a configurable number of blocks ahead) that the mixer never waits; if a block is late, the stream plays silence for that block and the debug data counts the underrun.
- **C API contract** (owner: the core module; checked by the ABI check in CI and by the C API tests):
  - Opaque `rkau_context*`. Event instances are 64-bit handles with an index and a generation count. Event ids and parameter ids are small integers from a lookup by name.
  - Plain C types: fixed-width integers, `float`, UTF-8 strings with a length, POD structs.
  - Each struct that can grow starts with `uint32_t struct_size`.
  - Functions are named `rkau_<object>_<verb>` (C API rules 2.3): for example `rkau_context_create`, `rkau_context_update`, `rkau_context_render`, `rkau_mix_load`, `rkau_event_file_load`, `rkau_event_find`, `rkau_event_play`, `rkau_param_find`, `rkau_instance_set_param`, `rkau_instance_set_position`, `rkau_instance_stop`, `rkau_instance_get_state`, `rkau_listener_set`, `rkau_bus_set_paused`, `rkau_snapshot_set_active`. The exact list comes with the features.
  - Each function that can fail returns `rkau_result`; `rkau_get_version` returns `uint32_t`, as in the template. Output through pointer arguments named `out_<name>`. A stale handle returns `RKAU_ERROR_STALE_HANDLE` and changes nothing.
  - Callbacks are a function pointer plus `void* user_data`.
  - `RKAU_VERSION_MAJOR`, `RKAU_VERSION_MINOR`, `RKAU_VERSION_PATCH`, `rkau_get_version()` and a version field in the context description. Semantic versions as in the template's ADR 0003.
- **Output:** `rkau_context_render(ctx, out_frames, frame_count)` writes interleaved float32 frames at the sample rate and channel count of the context. The mixer works in float32. Pitch changes and file sample rates that differ from the output rate go through one resampler; its quality is chosen with the benchmark.
- **Event logic on the game thread:** `rkau_context_update(ctx, dt)` applies parameter smoothing, curves, instance limits, virtual voice choice (by priority and audibility), ducking envelopes and snapshot fades, then sends the results to the mixer as commands. Time moves only by `dt` for this logic, so the host controls pause.
- **Instance state:** the game thread keeps the state of each instance (playing, virtual, stopping, ended). `rkau_context_update` changes an instance to ended when the mixer has set the finished flag of all its voices. `rkau_instance_get_state` reads this state and does no cross-thread work.
- **Instance limit:** each event sets what happens when it is at `max_instances`: do not start the new instance (default), stop the oldest, or stop the quietest.
- **Bus pause:** `rkau_bus_set_paused` pauses all voices under a bus; paused voices keep their position. The game uses it to pause game sound while menu sound plays.
- **Snapshot order:** each snapshot in the mix file has a `priority`. Active snapshots apply in priority order (higher last), each blended by its own fade amount, so a later snapshot sets a value over an earlier one.
- **Virtual voices:** a virtual voice keeps its play position and costs no decode or mix time. It becomes real again when it is among the loudest voices that fit in `max_voices`.
- **Load modes:** compressed (default; the file stays compressed in memory and decodes while it plays), decoded (decode fully at load), stream (read and decode small blocks while it plays). Loose files only in milestone 1.
- **3D:** panning to the output layout (stereo, 5.1, 7.1), distance attenuation (inverse, linear, or custom curve points; min and max distance), Doppler from the velocities of source and listener, sound cones. One listener object.
- **Hot reload:** the file interface reports changes. The data module parses the new file; on success, value changes apply to playing instances at once and changed sound files apply at the next play; on error the old data stays and the error is reported.
- **Notifications:** the host callback receives them inside `rkau_context_update`, on the game thread. "Ended" comes from the instance state change, so it never drops. "Marker reached" (from WAV cue points) goes through the fixed-size marker queue; when the queue is full, the audio thread drops the new marker notification and the debug data counts the drops. The queue size comes from the context description.
- **Memory:** all allocation through the host allocator with tags. Pool sizes (voices, virtual voices, instances, commands, notifications, stream buffers) come from the context description. Zero allocations on the audio thread; zero allocations on the game thread in a frame with no changes.
- **Errors and warnings:** through a host callback with file, line, column and message.
- **Third-party code:** an Ogg Vorbis decoder with a public domain or zlib-compatible licence (recommended: stb_vorbis, with fuzz tests in CI), so that games need no extra licence notice. The decoder must not call `malloc`: stb_vorbis gets a fixed work buffer per decoding voice from a pool on the host allocator (its `stb_vorbis_alloc` option), and the heap check proves it. The TOML parser is own code.
- **Licence:** zlib.

## Testing Decisions

- **What a good test is:** a test checks behavior that a user of the C API or of a module interface can see: rendered samples, notifications, result codes, errors, debug data. It does not check internal data structures. A test must stay valid when internals change.
- **Two levels of seams**:
  - **Main seam: the public C API**, driven by a headless test host. The host gives files from memory, a counting allocator, a fixed random seed, and calls `rkau_context_update` and `rkau_context_render` with a fixed `dt` and block size. All user-visible behavior is tested here.
  - **Module seams: the C++ interfaces of these modules**, for fast, detailed unit tests: the TOML parser (text in, values and errors out), the event and mix readers (TOML values in, runtime data and errors out), the decoders (file bytes in, samples and markers out), the 3D panner (positions and layout in, channel gains out), and the built-in effects (samples and settings in, samples out). Tests use only the public interface of each module.
- **Checks:**
  - Mix output (also through an offline render to a WAV file with the desktop WAV writer): rendered audio compared with stored golden WAV files, sample by sample, with a small tolerance. A failed test writes the actual WAV and a difference WAV next to the golden file.
  - Hand-computed references where possible: a sine at a known level through gain, panning and attenuation gives known values.
  - Event logic: variant pick order with a fixed seed, random ranges stay inside their limits, instance limits and their three behaviours, priority, virtual voices, instance states.
  - Bus pause and snapshot order: paused buses are silent and resume at the same position; two active snapshots give values in priority order.
  - Parameters, snapshots and ducking: values over time match the curves and fade times.
  - Threads: the command queue, marker queue, finished flags and stream rings under a stress test with a game thread and an audio thread (sanitizer job with ThreadSanitizer on Linux and macOS).
  - Handles: a stale handle returns the error code and changes nothing.
  - Hot reload: value changes reach playing instances; a broken file keeps the old data and reports file, line and column.
  - Errors: wrong TOML, unknown keys and missing files give the expected callbacks and no crash.
  - Memory: the counting allocator shows zero allocations inside `rkau_context_render` always and inside `rkau_context_update` in an unchanged frame, and no leaks at context destroy.
  - Decoders: WAV and Vorbis fixtures decode to the expected samples and markers; a fuzz test feeds broken files and expects an error and no crash.
- **Benchmarks:** the C API seam, measuring render time for 128 voices (Vorbis, 3D, one filter) per 512-frame block at 48 kHz, with 1,024 virtual voices present. The template's benchmark job compares each change with its base commit and fails it when it is more than 1.10 times slower and also more than 0.01 ms slower; shared runners are noisy, so this job is not a required check. The render benchmark is also listed as a no-allocation benchmark. The absolute target is checked on the reference machine (the maintainer's laptop) before the milestone ends and written in `docs/benchmarks.md`. Code review reads the benchmark result.
- **Demo for each feature:** an MP4 of the rendered audio with a moving waveform, and a waveform and spectrogram PNG next to a reference (a hand-computed signal, or the same sound in miniaudio where that makes sense).
- **Golden WAV compare:** the template's golden file compare is text only. The WAV compare (read WAV, compare with a tolerance, write the actual and difference files) is test support code that stays in this library, as ADR 0004 of the template says for single-library test code.
- **Prior art:** the template's test runner, text golden compare, heap check fixture and global new counter (`tests/support/`, family files), and the golden PNG compare and C API test host in `rakithq/rakit-ui`.
- **Checks that are manual:** the SDL3 adapter's move to a new default device is checked by hand with the sample (plug in headphones), because CI has no audio device.

## Out of Scope

- Interactive music: layers, timelines, beat-synced transitions, stingers (milestone 2).
- Packed sound banks and a bank build tool.
- More than one listener (split screen) and HRTF.
- Physics acoustics (occlusion and reverb from level geometry).
- Opus, FLAC, MP3 and console hardware codecs (the decoder plug-in interface is in scope).
- A language API for voice-over (the file interface pattern is in scope).
- Audio input (microphone, voice chat).
- Language bindings (C#, Rust, Lua, Python).
- Backend adapters other than SDL3.
- Paid tools (visual event editor, live profiler).
- Consoles and mobile platforms (the code follows console rules, but no builds).

## Further Notes

- Basis for the choices: the Rakit Audio design review of 2026-12-09 (20 decisions). Decisions that are hard to change go into ADRs in `docs/adr/`: no device code in the core, two thread roles and lock-free shared state (changes C API rule 7.3), `<cmath>` and `<atomic>` in the core (adds to coding conventions 3.2), TOML for event and mix data, own TOML parser, Vorbis decoder choice.
- Glossary terms (sound event, event instance, handle, variant, sound set, game parameter, curve, voice, virtual voice, bus, send, ducking, snapshot, listener, load mode, notification, marker, host) go into `GLOSSARY.md` with the first change.
- The sample depends on Rakit UI v0.1.0. If Rakit UI has no control that the sample needs, a keyboard key does that part.
