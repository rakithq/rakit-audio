# 30. MP3 streams count their frames only for a loop

Status: accepted (2026-12-25)

## Context

An MP3 file in memory has a table with the place of each frame, which the load
makes from all frame headers ([ADR 0028](0028-minimp3-for-mp3.md)). A stream
cannot do this: the library reads its file only while it plays, in blocks of
some kilobytes. But a stream must also start at a position, jump at the end of
its loop, and leave out the silence of the encoder. For these it needs the place
of a frame in the file, and nothing in the file tells it exactly:

- With a constant bit rate, all frames have the same size, or two sizes that
  differ by one byte: at 44.1 kHz, a padding byte keeps the mean size right. The
  place of a frame is a calculation then. But the file does not tell that its
  bit rate is constant, except in the header of LAME and FFmpeg.
- With a variable bit rate, the header of the encoder can have a table of 100
  places. Each is a byte with the value 0 to 255 for a part of the file, so in a
  song of four minutes, a place can be wrong by more than one second.
- A cover picture before the audio can have more than 1 MB.
- The length of the sound is in the header of the encoder or it is not known.

A loop and a section of music must be exact to the frame: else the loop has a
gap, and the layers of the section are not together. A start position only
starts a sound: a small error is not a problem there.

The options for the exact places of a variable bit rate:

- A. The load of the event file reads each streamed MP3 file once. The load then
  waits for the disk, for each file of the game.
- B. The first play of a sound counts the frames, and the sound keeps their
  places for the next plays.
- C. The library makes no MP3 stream with a variable bit rate and a loop.

## Decision

1. A stream finds its format from its first blocks, with the same functions as a
   file in memory (`src/codec/mp3_frames.cpp`). So a file has the same first
   frame, the same damaged frames and the same silence in each load mode. One case
   is different: when the file does not start with a tag or an MP3 frame, a stream
   looks for its audio only in its first blocks. Else it would read each file of
   an unknown format to its end.
2. A tag that is larger than the first blocks is not read: the stream goes on at
   the byte after it. When no MP3 frame is there, the tag tells a wrong size, and
   the search starts again after the first bytes of the tag. The bytes at the end
   of the file tell where its last frame ends; a stream reads them only when it
   needs that place.
3. **One bit rate.** The place of a frame is a calculation when the header of
   the encoder tells a constant bit rate, or when all frames in the first blocks
   have the same one. The result can be one byte wrong, because of the padding
   byte. So the search starts at the calculated place some frames before the
   target, and finds the real header there. The number of the frame comes from
   its place, and it is right while the place is wrong by less than half a
   frame. The walk to the target checks that each frame is where the calculation
   tells it. When one is not there, the file is damaged or has more bit rates:
   the sound then uses the ways of a variable bit rate. A last frame that is not
   whole, or other bytes at the end of the file, change no place. The frames
   after the first blocks can have another bit rate, for example when someone
   joined two files, and the size of the file does not show it. A start position
   can then be wrong, but a loop must be exact. So a loop uses the calculation
   only when the header of the encoder tells one bit rate for all bytes of the
   file.
4. **A loop** (`loop = true`) and a section of music count the MP3 frames
   (option B), when point 3 does not permit the calculation. The first play
   reads the file from its first frame to the loop end, decodes nothing, and
   starts after that. It reads as fast as the host completes the reads. The next
   plays use the places. Two plays at the same time share one count: the second
   one waits. A play that stops leaves the places that it has, and the next one
   goes on from there. A loop takes its start and its end from the bit rate or
   from the places, never one from each: in a damaged file they differ. A loop
   of the whole file needs no place, so it does not count when the header of the
   encoder tells the length.
5. A looped sound with a start position counts too. So the play starts at the
   exact frame, and its loop does not move. Only a sound that does not loop
   starts near the position.
6. **A sound that does not loop** never counts, because a long file would start
   late. With a variable bit rate, its start position goes near the frame: with
   the table of the encoder, else with the mean size of the first frames. A
   position in the first MP3 frames of the file is exact, because the search
   goes there from the first one. It also starts at the first one when the mean
   size tells a place after the end of the file: a file with a loud start and no
   table must still play from each position. After such a jump, the library does
   not know which frame plays. So it does not leave out the silence of the
   encoder at the end, and the sound plays to the real end of the file.
7. Before the first frame that the player hears, the decoder gets the frames that
   have the bytes and the sound for it (at most 511 bytes, and one or two
   frames). So the samples are right from the first one on, also after a jump to a
   near place.
8. The table of a sound has 512 places of 8 bytes. When it is full, it keeps
   each second place, so it is enough for a file of any size: a search walks over
   the frames between two places. The load makes the table for each looped sound
   with the load mode `stream`, also for WAV and Ogg Vorbis files, because it does
   not read the file and cannot know the format. It has the memory tag
   `RKAU_MEMORY_TAG_SOUND`.
9. The table is for one file: the size of the file and the place of its first
   frame. When the host has another file under the same path, a play empties the
   table. It waits until no other play searches in the old file.
10. The silence at the end is left out only when the header of the encoder fits
    the file: the byte count in it must be the size of the audio, or the library
    has counted the frames. A file that was cut plays to its end.
11. **Damage.** A stream leaves out broken frames as a file in memory does. In
    one render call, the search for the next good frame stops after about 16 KB,
    for each size of the blocks. When that is not enough, the sound is silent
    until the next call. This is no underrun: the bytes are there. In a section
    of music, silence takes the place of the missing frames at the end of the
    pass, so the layer stays on the bar. A stream with no good frame ends, and
    so does a loop with no good frame in it.
12. A stream that starts as an MP3 file and has no audio, or that has too little
    memory for the decoder, ends with a warning that names the file. A stream of
    another format ends with no warning, as before.
    ([ADR 0031](0031-files-by-path-and-the-length-of-a-sound.md) changes this:
    each stream that cannot play gives a warning.)
13. The decoder and the counter of the frames take bytes in order. They do not
    need the size of the file or the length of the sound. So a later interface for
    a stream with no end can use them.
14. The memory of the decoder is `decoder_memory_size`, as for an Ogg Vorbis
    stream. An MP3 stream needs less than 48 KB of it: the decoder, the samples of
    one frame, and a copy of the state of the decoder for the loop start and for
    the ending, or the counter.

This changes point 11 of ADR 0028, which left the streams out.

## Consequences

- The first play of a looped MP3 file with a variable bit rate starts late. With
  the default settings and 60 updates for each second, a loop of four minutes at
  128 kbit/s needs about half a second more. It reads the file up to the loop
  end two times. A game can play the event once with no volume before it needs
  it. Ogg Vorbis files, and MP3 files with a constant bit rate and the header of
  LAME or FFmpeg, need no count.
- Each looped sound with the load mode `stream` takes about 4 KB more memory.
- With a constant bit rate, all places are exact, also for a file with no header
  of an encoder. But a loop of such a file counts, and the file does not tell
  the silence of its encoder, so a loop to its end has a gap.
- A damaged file with a constant bit rate keeps the places that its bit rate
  tells. The file in memory leaves the broken MP3 frames out, so its next frames
  come earlier. The walk of point 3 sees only damage near the place. So a loop
  after other damage is as long as in the event file, but it can start some MP3
  frames away from the loop of the file in memory. Only a count for each loop
  could prevent this, and then each good file would start late too.
- A file whose first blocks have one bit rate, and whose next ones have another,
  can start at a wrong place when it does not loop. The walk of point 3 finds the
  change only near the target.
- A game that changes a stream file and does not tell the library can hear a
  loop of the old file and one of the new file at the same time. Each is right.
