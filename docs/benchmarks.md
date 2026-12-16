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

The milestone target (128 voices of Vorbis files with 3D panning and a
filter, in less than 0.5 ms for each block of 512 frames) needs the later
tickets. `render_64_voices` is the first step to it.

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

## Compare with the base in CI

The CI job "C API benchmarks (against the base)" builds the benchmarks of
the pull request and of its base on the same runner, and runs them in turns
with `scripts/compare-benchmarks.py`. A benchmark fails when it is more than
1.10 times slower than the base and also more than 0.01 ms slower. Add
`--no-allocation NAME` to `NO_ALLOCATION` of the job for each benchmark that
must not allocate. The job writes a table to the summary of the run.

Shared runners are noisy, so the job is not a required check. Check the
absolute targets on one reference machine, and write the machine and the
numbers in this file.
