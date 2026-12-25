# Benchmarks

The C API benchmarks are for development only: the library never links to
them, the build makes them only when `RAKIT_AUDIO_BUILD_BENCHMARKS` is on,
and the install and the release package do not contain them.

```sh
cmake --preset release -DRAKIT_AUDIO_BUILD_BENCHMARKS=ON
cmake --build build/release --target rakit_audio_benchmarks
build/release/benchmarks/rakit_audio_benchmarks
```

Each benchmark prints one JSON line with its name (`benchmark`), the number
of samples, the median, the 99th percentile (p99) and the minimum time in
milliseconds, the allocations of the library in all timed samples, and the
commit of the build. `--filter TEXT` runs only the benchmarks whose name has
TEXT.

| Benchmark | What it measures | Target |
| --- | --- | --- |
| `get_version` | 10,000,000 calls of `rkau_get_version` | none |
| `render_64_voices` | 20 render blocks of 512 stereo frames at 48 kHz, with 64 voices of a 16-bit mono WAV file at 48 kHz | no allocation |
| `render_64_voices_pitched` | the same with a 44.1 kHz file and a random pitch from -3 to +3 semitones, so that each frame goes through the resampler | no allocation |
| `render_64_voices_buses` | the voices of `render_64_voices` on four buses of a mix file (two below a parent bus with a high-pass filter, low-pass filters and volumes) and the limiter of the master bus | no allocation |
| `render_64_voices_reverb` | the mix of `render_64_voices_buses`, where each of the four buses also sends to a bus with a reverb | no allocation |
| `render_64_voices_3d` | the voices of `render_64_voices_pitched` as 3D events on a circle around the listener, at distances from 1 to 8: each voice mixes to mono and pans to the output | no allocation |
| `render_64_voices_mp3` | the same with a stereo MP3 file at 48 kHz and 128 kbit/s that each voice decodes | no allocation |
| `render_128_voices_1024_virtual` | 20 render blocks of the full scene: 128 real voices of a looped 44.1 kHz mono Vorbis file as 3D events, each with a low-pass filter of its own, and 1,024 virtual voices farther away | no allocation; 10 ms (0.5 ms for each block) |
| `render_moving_scene` | 20 render blocks of the full scene, where each sound moved before the block, so that all volumes and pans ramp | no allocation |
| `update_1152_instances` | 20 calls of `rkau_context_update` for the full scene, where each sound moved before the call: the choice of the real voices and the new pans | no allocation |

## Resampler choice

Pitch changes and sound files with another rate than the output go through
one resampler (spec, Output). `rakit_audio_resampler_choice` compared three
ways to read a sound between its frames, on the reference machine (Intel
Core Ultra 5 225U laptop, GCC release build, 2026-12-11):

```sh
cmake --build build/release --target rakit_audio_resampler_choice
build/release/benchmarks/rakit_audio_resampler_choice
```

| Resampler | ns for each voice frame | 1 kHz | 5 kHz | 10 kHz |
| --- | --- | --- | --- | --- |
| linear | 4.5 | 54.6 dB | 26.8 dB | 15.0 dB |
| 4-point Hermite | 8.2 | 89.4 dB | 45.0 dB | 24.1 dB |
| 8-tap windowed sinc (Lanczos, a = 4, table of 1024 steps) | 12.1 | 53.7 dB | 57.0 dB | 57.9 dB |

The time is the median for one voice and one output frame (64 voices, 512
frames, a pitch of +3 semitones). The dB values are the signal to error
ratio of a sine tone in a 44.1 kHz file, played at 48 kHz, against the
exact sine.

The library uses 4-point Hermite interpolation:

- It costs about twice the linear time, and it is 35 dB better at 1 kHz
  and 18 dB better at 5 kHz, where most of the energy of game sounds is.
- The sinc is better above about 5 kHz, but it costs 1.5 times more, it is
  worse at 1 kHz (the ripple of a short window), and its weight table
  (32 KiB) would need memory for each context, because the core has no
  global state.

With Hermite, `render_64_voices` (no resampling: the frames are read
directly) takes the same time as with the linear resampler before
(2.2 ms for 20 blocks on the reference machine), and
`render_64_voices_pitched` takes 4.5 ms for 20 blocks (0.22 ms for each
block of 512 frames with 64 voices).

## Buses

`render_64_voices_buses` takes 3.2 ms for 20 blocks on the reference
machine (0.16 ms for each block of 512 frames), against 2.3 ms for
`render_64_voices`: the five buses, their filters and the limiter add
about 0.045 ms to each block.

## Reverb

`render_64_voices_reverb` takes 1.42 ms for 20 blocks on the reference
machine in its performance power profile (2026-12-16), against 1.00 ms for
`render_64_voices_buses` in the same runs: a stereo reverb with four sends
adds about 0.02 ms to each block of 512 frames. When the tail has ended, the
reverb does no work.

## MP3

`render_64_voices_mp3` takes 8.2 ms for 20 blocks on the reference machine in
its performance power profile (GCC release build, 2026-12-25): 0.41 ms for each
block, so one voice takes about 0.6 ms for each second of stereo sound. The same
sound as an Ogg Vorbis file with about the same bit rate takes 4.8 ms, so an MP3
voice costs about 1.7 times as much.

One call of the MP3 decoder uses 17,024 bytes of the stack (GCC, x64; 16,704
bytes without the SIMD instructions). The memory of a voice has 15,888 bytes, in
its decoder slot.

## Full scene

The milestone target is the scene of `render_128_voices_1024_virtual` in less
than 0.5 ms for each block of 512 frames. On the reference machine in its
performance power profile (GCC release build, 2026-12-22), the benchmark
takes 8.0 ms for 20 blocks: **0.40 ms for each block, so the target is met**.
One block is 10.7 ms of sound, so the scene takes 4% of one processor core. No
block allocates.

The resampler, the filters of the voices, the volumes, the pans and the inverse
MDCT of the Vorbis decoder use the SIMD instructions of the processor
([ADR 0026](adr/0026-own-simd-layer.md)). This table has the time for each block
with the loops of each kind, on the same machine. "Before" is version 0.2.1.

| Benchmark | Before | Plain loops | SSE2 | AVX2 |
| --- | --- | --- | --- | --- |
| `render_64_voices` | 0.025 ms | 0.024 ms | 0.013 ms | 0.009 ms |
| `render_64_voices_pitched` | 0.069 ms | 0.068 ms | 0.032 ms | 0.020 ms |
| `render_64_voices_filtered` | 0.167 ms | 0.183 ms | 0.070 ms | 0.040 ms |
| `render_64_voices_3d` | 0.076 ms | 0.068 ms | 0.033 ms | 0.021 ms |
| `render_128_voices_1024_virtual` | 0.80 ms | 0.83 ms | 0.47 ms | 0.40 ms |
| `render_moving_scene` | 0.91 ms | 0.86 ms | 0.50 ms | 0.41 ms |

Only the last two play Vorbis files.

Before the SIMD instructions, a block took 0.78 ms (2026-12-16), with these
parts:

| Part | Share | Time for each block |
| --- | --- | --- |
| Vorbis decode (the inverse MDCT, the codebooks, the floor) | 54% | 0.42 ms |
| Low-pass filters of the voices | 21% | 0.17 ms |
| Resampler, volumes and pans | 16% | 0.12 ms |
| 1,024 virtual voices | 1% | 0.01 ms |
| Output, commands, the rest | 8% | 0.06 ms |

The shares come from a sampling profile of the benchmark (one sample for each
millisecond of processor time, 2,296 samples). The same scene without the
virtual voices takes the same time within the noise, and without the filters
0.6 ms.

Before this scene had a benchmark, 128 voices of this kind took 1.65 ms:
each voice had decoder tables of its own, which did not fit in the cache
together, and the mixer asked the decoder for each frame. Files with the same
encoder settings now share their tables, and the mixer reads whole runs of
frames (ADR 0016).

A Vorbis sound that comes back must find its position and decode two packets.
When all 128 voices change to other sounds in the same block, that block takes
about 4 ms on the reference machine: 0.03 ms for each sound that comes back.

`update_1152_instances` takes 1.4 ms for 20 updates: 0.07 ms for each update
on the game thread.

## Compare with the base and the last release in CI

The CI job "C API benchmarks (against the base)" builds the benchmarks of
the pull request and of its base on the same runner, and runs them in turns
with `scripts/compare-benchmarks.py`. A benchmark fails when it is more than
1.10 times slower than the base and also more than 0.01 ms slower. Add
`--no-allocation NAME` to `NO_ALLOCATION` of the job for each benchmark that
must not allocate. The job writes a table to the summary of the run.

The job "C API benchmarks (against the last release)" does the same with the
last version tag that the branch contains. It finds many small slow changes
that together are too much. When the files are the same as in that release,
the job takes the release before it. A failure of this job only does not have
to come from the pull request itself: look at the changes since that release
too. A new benchmark has nothing to compare with until the next release, and
with no release the job only runs the benchmarks. A benchmark that was renamed
or removed after the last release fails the job until the next release.

Shared runners are noisy, so the two jobs are not required checks. Check the
absolute targets on one reference machine, and write the machine and the
numbers in this file.
