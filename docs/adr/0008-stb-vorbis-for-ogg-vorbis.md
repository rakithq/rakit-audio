# 8. stb_vorbis decodes Ogg Vorbis, in fixed work memory

Status: accepted (2026-12-11)

## Context

Games keep most sound in Ogg Vorbis files: the format is free, small and
good. Rakit Audio must play them in all three load modes (spec, user story
13): compressed (decode while it plays), decoded (decode at load) and
stream (read blocks from the host while it plays).

The decoder runs in the core, so it must follow the core rules: all memory
from the host allocator, no `malloc`, no static state that changes, and no
wait or allocation on the audio thread (c-api-rules.md, rule 7, and ADR
0005). Games must not need a licence notice for it (spec, Implementation
Decisions).

The options:

- A. libvorbis with libogg (BSD licence). The reference decoder, but it
  allocates with `malloc` during decode, and a game must show its licence
  notice.
- B. stb_vorbis (public domain or MIT, one C file). It can get all of its
  memory from one buffer of the caller (`stb_vorbis_alloc`), and it has a
  push API that decodes from blocks of the caller.
- C. An own decoder. Much work, and Vorbis decoders are a common target of
  attacks with broken files.

## Decision

1. Rakit Audio uses stb_vorbis, under its public domain option. The file is
   in `third_party/stb_vorbis/` with no change, pinned to one upstream
   commit; `third_party/stb_vorbis/README.md` gives the commit, the git
   blob ids that prove the source, and the steps of an update.
2. `src/codec/vorbis_stb.c` compiles it with the push API only, no comment
   data, and at most 2 channels. Each decoder gets its work buffer from the
   context: a slot of the decoder pool (`max_decoders` slots of
   `decoder_memory_size` bytes) or, for the decoded mode, temporary memory
   of one load. Macros replace `malloc`, `free` and `alloca` with a function
   that gives null, `qsort` with an own heap sort (the `qsort` of some C
   libraries calls `malloc`), and the static CRC table with one that has its
   values at compile time. The heap check test proves that the object file
   names no heap function. The public functions of stb_vorbis get the
   prefix `rakit_audio_`, so that a game that links its own copy gets no
   duplicate symbols. A last macro replaces the inverse MDCT with the one of
   the library where that one has SIMD instructions
   ([ADR 0026](0026-own-simd-layer.md)).
3. A file that needs more memory than `decoder_memory_size` does not open.
   For the compressed and decoded modes, the load finds this and gives a
   warning; for the stream mode, the first play finds it and plays no sound
   (stream reads are asynchronous, so a load cannot read the file). A file
   from libvorbis needs 170 KiB to 220 KiB (mono 22,050 Hz to stereo
   48,000 Hz, quality 0 to 10), so the default of 256 KiB fits all of them.
4. The decoder opens on the game thread (in `rkau_context_update`, or at
   load), where the header and code book setup runs. The audio thread only
   decodes packets. A looped sound starts again with a copy of the decoder
   state right after the open, so the loop has no gap and decodes the same
   frames as the first play.
5. The code of stb_vorbis gets no warnings of the project and no
   clang-tidy, so that the file stays the same as upstream. The wrapper
   `src/codec/vorbis.cpp` follows all project rules. The undefined behavior
   sanitizer checks stb_vorbis too, except `shift-base`: its page search
   shifts a byte into the sign bit of an `int` on purpose
   (`data[i+25]<<24`), which all target compilers make the expected value.
   The first fuzz run found it.
6. A fuzz test feeds broken Vorbis and WAV files to the decoders. It runs as
   a normal test with a fixed seed in each CI job (with the sanitizers in
   the sanitizer jobs), and as a libFuzzer job with the address and
   undefined behavior sanitizers: for a short time on each pull request, and
   for 10 minutes each week.

## Known problems of stb_vorbis

- CVE-2019-13217 to CVE-2019-13223 (found by ForAllSecure with Mayhem) were
  fixed in version 1.17 (2019).
- GitHub Security Lab reported eight memory faults in version 1.22
  (GHSL-2023-165 to GHSL-2023-172, October 2023): writes out of bounds in
  `start_decoder` (from a negative length of the vendor string and an
  integer overflow in `setup_malloc`), a free of an uninitialized pointer
  and a null pointer read in `vorbis_deinit`, and a wild read in
  `vorbis_decode_packet_rest`. The pinned version (1.25) checks the size
  in `setup_malloc`. The vendor string code is not compiled
  (`STB_VORBIS_NO_COMMENTS`). Rakit Audio never calls `stb_vorbis_close`
  (the work buffer goes back to its pool), but a failed open still runs
  `vorbis_deinit`; with a work buffer, its frees (`setup_free`) return at
  once. The fuzz test runs `start_decoder`, a failed open and the packet
  decode on each input, so a fault of this kind shows as a sanitizer error.
- stb_vorbis cannot open a file whose comment header goes over more than
  one Ogg page (about 64 KB, for example a large cover image): the load
  warns that the file is not valid. libvorbis plays such files. The header
  of rkau_event_file_load names the limit.

## Consequences

- Games need no licence notice for the decoder.
- The decoder never allocates: its memory has a fixed size per slot and is
  visible to the host as part of the decoder pool.
- Each play of a compressed sound and each stream runs the setup of the
  file on the game thread, about the work of a small load. A later change
  can share the setup data of one file between plays if this costs too
  much.
- An update of stb_vorbis needs a check of new heap calls and static state
  (the steps in `third_party/stb_vorbis/README.md`).
- The restart of a loop copies the state struct of stb_vorbis, which is
  internal to it: the loop golden tests show when an update breaks this.
