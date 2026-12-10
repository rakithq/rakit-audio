# Rakit Audio

Rakit Audio is a game audio library in C++23 with a stable C API. It gives a
mixer and data-driven sound events: a sound designer writes the events and the
mix in TOML files, and the game plays an event by name. A change to a TOML
file applies while the game runs (hot reload).

> **Status: in development.** Milestone 1 is in progress. Before 1.0, each
> minor version can break the API. See
> [docs/specs/m1-sound-test-room.md](docs/specs/m1-sound-test-room.md) for
> milestone 1.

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

The C API benchmarks and the CI compare with the base commit are in
[docs/benchmarks.md](docs/benchmarks.md).

## ABI check

```sh
sh scripts/abi-check.sh develop
```

It needs Linux, Python 3, and `abidiff` and `abidw` (package
`abigail-tools`). See
[docs/c-api-rules.md](docs/c-api-rules.md), section 9.

## Releases

Each release has a tag `vX.Y.Z` on `main`. The steps to make a release are in
[docs/releasing.md](docs/releasing.md).

## License

zlib. See [LICENSE](LICENSE).
