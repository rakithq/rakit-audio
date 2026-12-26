# 28. minimp3 decodes MP3, and a table has the place of each frame

Status: accepted (2026-12-25)

## Context

Many sound files that a developer gets are MP3 files. With no MP3 decoder, each
of them needs a conversion before the game can play it. The last MP3 patents
ended in 2017, so a game needs no licence for the format.

An MP3 file is hard to play at an exact place, for these reasons:

- An encoder adds silence at the start and at the end, and the format has no
  field for it. LAME writes the length of the silence into a first frame with
  no sound (the Xing or Info header), and FFmpeg does so too.
- A frame can use bytes of the frames before it (the bit reservoir, at most 511
  bytes), and its sound goes on in the next frame. So a decoder that starts at a
  frame does not give the right samples at once.
- With a variable bit rate, only a walk over all frames tells the place of a
  time and the length of the file.
- Nothing marks an MP3 file. Its frames start with 11 set bits, which other data
  has too, and tags of other formats stand before and after the frames.

The decoder must follow the core rules: no heap, no static state that changes,
and no wait on the audio thread ([ADR 0008](0008-stb-vorbis-for-ogg-vorbis.md)
has the same list).

The options:

- A. minimp3 (public domain, one C file). It decodes one frame with a state of
  the caller, uses no heap, and has SIMD code for x64 and ARM64. It
  clears its state at a broken frame. Its second file, `minimp3_ex.h`, reads tags
  and jumps, but it uses the heap.
- B. dr_mp3 (public domain, one C file). It comes from minimp3 and adds a file
  reader that uses the heap.
- C. libmpg123 (LGPL) or FFmpeg (LGPL). They are large, and their licences do not
  fit a static library in a closed game.

## Decision

1. Rakit Audio uses minimp3. `third_party/minimp3/` has `minimp3.h` with no
   change, pinned to one upstream commit that has the fixes of December 2026 for
   reads after the end of the data; its `README.md` gives the commit and the
   hashes. `minimp3_ex.h` is not used.
2. `src/codec/mp3_dec.c` compiles it for Layer III only, with float samples and
   the prefix `rakit_audio_` for its public functions, so that a game with its
   own copy of minimp3 gets no duplicate symbols. The SIMD code is on only
   where each processor of the target has it (SSE2 on x64, NEON on ARM64):
   elsewhere minimp3 asks the processor at run time and keeps the answer in
   static state. `RKAU_SIMD=0` turns it off too.
3. `src/codec/mp3_file.cpp` reads the file. The load goes over the headers of
   all frames, decodes nothing, and keeps a table with 8 bytes for each frame:
   the offset of the frame, and how far before it a decoder must start. The walk
   runs two times, so that the table gets memory of the exact size once. A 3
   minute file at 44.1 kHz has 6,891 frames, so its table has 54 KiB.
4. A voice that jumps feeds the reservoir with the bytes of the frames before
   the target, decodes the last one of them (two for MPEG 2 and 2.5, whose
   frames have half the length), and then the target. The samples are then
   the same bits as in a play from the start. The fuzz test checks this for
   broken files too.
5. The sound has exactly the frames of its source when the file tells the
   silence. The start then loses the delay of the encoder and the 529 frames that
   each decoder adds, and the end loses the rest of the padding. The library
   takes the numbers only when the text of the encoder is `LAME`, `Lavf` or
   `Lavc`, removes the end only when the header tells the frame count that the
   file has (so not from a file that was cut), and ignores numbers that leave
   less than 64 frames of the file. A file with no such data plays as it is.
6. The frame with the Xing, Info or VBRI header never makes sound, also when it
   does not tell the silence. A checksum moves all bytes after the header of a
   frame by 2. Some encoders move their header with it, and LAME does not, so
   the library looks at both places.
7. The content decides the format, after the WAV and the Ogg Vorbis check, and a
   decoder plug-in comes before all of them. Three frame headers in a row
   must fit to each other, or two that end the file. A file that starts with an
   ID3 tag is an MP3 file too, so that its warning tells the right reason.
8. A frame counts as damaged when no good header follows it at its end, when
   its side information is broken, when it needs bytes that are gone, or when its
   sample rate or channel count is not the one of the first frame. Damaged frames
   are left out of the table: the sound goes on with the next good frame, with
   no silence for the missing part. The stereo mode and the bit rate can change
   from frame to frame.
9. A voice of an MP3 file uses a decoder slot of `max_decoders`, as an Ogg
   Vorbis file does. It needs about 16 KB of it: the state of minimp3 and the
   samples of one frame.
10. Files in free format (a bit rate of 0 in the header) are not supported.
    Their frames do not tell their size, so a reader must search for each next
    header, which other data can look like. Common encoders do not write this
    format unless the user asks for it.
11. MP3 streams are not part of this decision. The load of a stream cannot
    read the file, so the first play finds the format: the instance ends with a
    warning that names the file. [ADR 0030](0030-mp3-streams.md) changes this:
    MP3 files play as streams.
12. The build option `RKAU_MP3` (`RAKIT_AUDIO_MP3`) leaves the decoder out. A
    test checks that such a library has no symbol of it.

## Consequences

- Games need no licence notice for the decoder.
- One decode call uses about 17 KB of the stack of the audio thread, most of it
  the scratch memory of minimp3. The docs tell so, for games that make this
  thread themselves.
- The decoder adds about 42 KB of code (GCC, x64). A second of stereo sound at
  128 kbit/s takes about 0.6 ms of processor time on the reference machine
  ([benchmarks](../benchmarks.md#mp3)).
- The load of a file reads all its frame headers. The bytes of a tag are only
  skipped, but they stay in memory with the file.
- `mp3_dec.c` uses functions and the state of minimp3 that are internal to it:
  the side information and the reservoir. An update must check them (the steps
  in `third_party/minimp3/README.md`), and the tests of the start positions show
  a mistake.
- Ogg Vorbis stays the better choice for music that loops: it has no silence of
  the encoder, and its comments can have the loop points.
