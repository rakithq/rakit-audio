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
| `render_64_voices` | 20 render blocks of 512 stereo frames at 48 kHz, with 64 voices of a 16-bit mono WAV file | no allocation |

The milestone target (128 voices of Vorbis files with 3D panning and a
filter, in less than 0.5 ms for each block of 512 frames) needs the later
tickets. `render_64_voices` is the first step to it.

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
