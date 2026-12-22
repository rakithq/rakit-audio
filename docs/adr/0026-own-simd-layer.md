# 26. The hot loops use an own SIMD layer

Status: accepted (2026-12-22)

## Context

The milestone target is 128 real voices with a filter each and 1,024 virtual
ones in less than 0.5 ms for each block of 512 frames
([benchmarks](../benchmarks.md)). With plain C++ loops, a block takes 0.8 ms
on the reference machine. The compilers do not make SIMD code (one instruction
for many samples) from the most expensive loops: in the filters, each sample
needs the result of the one before, and the resampler reads from a different
place for each sample.

A build for x64 can use SSE2 (4 floats at once) on each processor. AVX2 (8
floats at once) is faster, but a program with AVX2 instructions stops on a
processor that does not have them. ARM64 has NEON (4 floats at once) on each
processor.

A prototype made the same loops with Google Highway, with xsimd and with a
thin layer of our own. On a laptop and on a desktop PC, the own layer was as
fast as Highway. xsimd did not compile with MSVC for a mix of SSE2 and AVX2.

The choice is hard to change: all the hot loops are written over the
operations of the layer, and other Rakit libraries can use it later.

## Decision

### The layer

1. The files in `src/simd/` are a thin layer over the intrinsics of the
   compilers. The types `Sse2`, `Avx2` and `Neon` have the same operations, so
   a loop is a template over one of them, and exists once in the code. A new
   processor family, for example the one of a console, needs one new file.
2. The layer has only the operations that a loop of the library needs.
3. The layer contains nothing about audio. When a second Rakit library needs
   it, its files become family files
   ([ADR 0004](0004-family-files-copied-into-each-library.md)).

### The choice at run time

4. One build works on each processor of its family. When the host creates a
   context, the library examines the processor with the CPUID instruction, and
   the mixer of the context takes the best loops that the processor has. The
   library makes no call to the operating system for it, and keeps no global
   state.
5. Only the functions between two macros of the layer can have AVX2
   instructions. MSVC has no such limit, so there the file with these functions
   gets the option `/arch:AVX2`, and it contains nothing else. Such a function
   must not use an inline function of another header: the linker keeps one copy
   of an inline function, and if it was the one with AVX2 instructions, the
   program would stop on an older processor. This is also the reason for the C
   arrays in these loops.

### The loops

6. `MixLoops` is a table with the loops of the mixer: the resampler of a mono
   sound, the filter of a voice with one channel, the ramp of a volume, and the
   pans to stereo and to 7.1. Stereo sounds, 5.1 and the filters of the buses
   keep their plain loops: they are a small part of the time.
7. The plain C++ loops stay. They tell what the other ones must compute, and
   they run on a processor that has no SIMD version. The build option
   `RKAU_SIMD` (CMake: `RAKIT_AUDIO_SIMD`) with the value 0 builds only them.
8. The sound of the versions is the same but for the last bits of a sample. A
   test compares each version with the plain loops, with the tolerance of the
   golden WAV files (0.00001).
9. The filter computes 8 samples at once. The filter is linear, so each output
   is a sum with fixed weights: of the state before the 8 samples, and of the
   inputs up to its own one. The loop computes the weights for each run again,
   so a voice needs no more memory. This works only while the cutoff does not
   move. So a voice filter now starts to move only when a cutoff changes, and
   not when only the volume or the place of the voice changes.
10. The inverse MDCT of the Vorbis decoder, which makes the samples of a block
    from its spectrum, has SIMD versions too (`src/codec/mdct_simd.hpp`). It
    uses another algorithm than the one of stb_vorbis: an FFT with stages of 4
    values that needs no step to sort them. The file of stb_vorbis does not
    change ([ADR 0008](0008-stb-vorbis-for-ogg-vorbis.md)): a macro in
    `src/codec/vorbis_stb.c` sends its one call of the transform to ours. The
    tables of our transform take the place of the ones of stb_vorbis, so a
    decoder needs no more memory. The transform of stb_vorbis is the plain
    version. The decoder takes its version when it opens.

### Not used

- Google Highway. It is a good library with more operations and more
  processors. But it is a large dependency for about 20 operations, and on a
  console with a compiler that it does not know, we would depend on it.
- One build for each kind of processor. A game would need to ship several
  programs or libraries.
- Only the automatic SIMD code of the compilers. It changes with each compiler
  version, and it does not find the loops that take the most time.
- A bit for `RKAU_SIMD` in `rkau_get_build_options`. The option does not change
  what the library can do.

## Consequences

- The C API, the ABI and the event files do not change.
- Two computers can render a sound with a difference in the last bits. A game
  that needs the same bits everywhere must build with `RKAU_SIMD` 0, and with
  the same compiler and options.
- We write and test the code for each processor family ourselves. The CI runs
  the tests on x64 and on ARM64.
- A processor with SSE2 and no AVX2 is slower than one with AVX2, but still
  faster than with the plain loops.
