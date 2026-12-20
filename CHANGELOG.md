# Changelog

The changes in each release. The rules for the version numbers are in
docs/adr/0003-semantic-versioning.md.

## 0.1.0 (2026-12-20)

The first release, at the end of milestone 1. A game plays sound events from
TOML files through the C API, with a bus mix, effects, snapshots, 3D sound
and hot reload. The sound test room sample shows all parts. Before 1.0, each
minor version can break the C API and the ABI.

### Features

- **samples:** add the sound test room with Rakit UI controls ([#24](https://github.com/rakithq/rakit-audio/pull/24))
- **audio:** add debug data for voices, bus levels, render times and memory ([#23](https://github.com/rakithq/rakit-audio/pull/23))
- **audio:** add decoder and effect plug-in interfaces ([#22](https://github.com/rakithq/rakit-audio/pull/22))
- **audio:** reload changed event, mix and sound files while they play ([#19](https://github.com/rakithq/rakit-audio/pull/19))
- **audio:** keep sounds without a voice as virtual instances ([#18](https://github.com/rakithq/rakit-audio/pull/18))
- **audio:** add snapshots with fades and priority to the mix file ([#12](https://github.com/rakithq/rakit-audio/pull/12))
- **audio:** add reverb, sends between buses and ducking to the mix file ([#11](https://github.com/rakithq/rakit-audio/pull/11))
- **audio:** play 3D events with a listener, pans, distance, cones and Doppler ([#10](https://github.com/rakithq/rakit-audio/pull/10))
- **audio:** drive sounds with game parameters, curves and sound sets ([#9](https://github.com/rakithq/rakit-audio/pull/9))
- **audio:** decode IMA ADPCM WAV files and give WAV marker notifications ([#8](https://github.com/rakithq/rakit-audio/pull/8))
- **audio:** load mix files with a bus tree, bus filters, a master limiter and bus pause ([#7](https://github.com/rakithq/rakit-audio/pull/7))
- **audio:** play Ogg Vorbis in compressed, decoded and stream load modes ([#6](https://github.com/rakithq/rakit-audio/pull/6))
- **audio:** add variants, random volume and pitch, fades, loops, priorities, instance limits and ended notifications ([#5](https://github.com/rakithq/rakit-audio/pull/5))
- **audio:** add the SDL3 backend adapter, the desktop file interface and the tiny sample ([#4](https://github.com/rakithq/rakit-audio/pull/4))
- **audio:** play sound events from TOML event files ([#3](https://github.com/rakithq/rakit-audio/pull/3))
- **audio:** add the context, the offline render and the golden WAV compare ([#2](https://github.com/rakithq/rakit-audio/pull/2))
