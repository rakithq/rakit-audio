# Spec: Rakit Audio — MP3 files, files by path, and the length of a sound

Status: ready

## Problem Statement

Rakit Audio plays WAV and Ogg Vorbis files that an event file names. Three things that games need are missing.

Many music files are MP3 files, also the ones that a player has on the computer. Today a game must write a decoder plug-in for them. MP3 files also have traps: a cover picture of more than 1 MB can stand before the first sound, encoders add silence at the start and at the end, and some files are damaged.

A game that has a music player or a list of recordings does not know its files when the sound designer writes the event files. It wants to give a path and hear the file. It also wants to show how long the sound is.

The desktop helper of the library cannot stream. A small game that uses it keeps each music file in memory, or writes its own read thread.

## Solution

The library decodes MP3 files in all load modes, for events, for layers of music and for files by path. It skips the tags and removes the silence of the encoder, so that a loop has no gap and a layer is not late.

One call plays a file by its path, with no event file. It gives an instance as a play of an event does.

One call gives the length of an instance, and tells if it is exact, an estimate or not known.

The desktop helper gets a stream interface with one read thread. A game turns it on; the core still has no threads.

## User Stories

### Sound designer

1. As a sound designer, I want to use MP3 files in event files, so that I do not have to convert them.
2. As a sound designer, I want an MP3 loop with no gap, so that it sounds as the WAV file that it came from.
3. As a sound designer, I want an MP3 layer to stay with the other layers of its section, so that they sound as one recording.
4. As a sound designer, I want a warning that names a broken MP3 file, so that I find it.

### Game programmer

5. As a game programmer, I want to play a file by its path with one call, so that my game can play files that no event file names.
6. As a game programmer, I want to choose the bus, the volume, the loop, the start position, the fade in and the load mode of that play, so that it fits my game.
7. As a game programmer, I want to stop and pause it and to get its position as for an event, so that I learn one way.
8. As a game programmer, I want the length of a sound that plays, so that I can show the time that is left.
9. As a game programmer, I want to know if the length is exact, so that I do not show a wrong one as right.
10. As a game programmer, I want to stream files from disk with the desktop helper, so that I do not write a read thread.
11. As a game programmer, I want to leave the MP3 decoder out of my build, so that I do not ship code that I do not use.
12. As a game programmer with my own MP3 decoder plug-in, I want it to work as before.

### Player

13. As a player, I want my own music files to play, also with a large cover picture and with damage in the middle.

## Implementation Decisions

- **Decoder**: minimp3 (CC0), only `minimp3.h`, in `third_party/minimp3/` with no change, pinned to one commit that has the fixes for reads past the end of the data. The library has its own code for tags, length and jumps, so `minimp3_ex.h` is not used. The names of its functions do not collide with a copy of minimp3 in the game.
- **Formats**: MPEG 1, 2 and 2.5 Layer III, mono and stereo, with a constant or a variable bit rate.
- **Detection**: by the content, after WAV and Ogg Vorbis. More than one frame header in a row must fit, so that another file is not taken for an MP3 file. A decoder plug-in that fits the file still comes first.
- **Build option**: `RAKIT_AUDIO_MP3` / `RKAU_MP3`, on by default, with a bit in `rkau_get_build_options`. `RKAU_SIMD` = 0 also gives the plain version of the MP3 decoder.
- **Tags**: ID3v2 at the start, and ID3v1 and APE at the end, are skipped at any size. A stream does not read a large tag: it goes on after it.
- **Encoder silence**: when the header of the file tells it (the LAME extension of the Xing or Info frame), the library removes the silence at the start and at the end. Frame 0 is then the first real sample, for positions, loop points and the length. Without this data, the file plays as it is.
- **Damage**: the decoder goes to the next good frame. The missing part gives no silence. A frame with another sample rate or another number of channels than the first counts as damage. The search for the next frame does a limited amount of work in one render call.
- **Memory**: an MP3 voice in memory uses a decoder slot (`max_decoders`), as an Ogg Vorbis voice does. A stream uses the decoder memory of its stream.
- **Places in a file in memory**: the load reads all frame headers once and keeps a small table, so jumps and the length are exact.
- **Places in a stream**: with a constant bit rate, the byte of a frame is a calculation. With a variable bit rate, a start position goes to a near place with the table in the header of the file; the error can be more than one second in a song of four minutes. Loop points and the end of a section of music are always exact: the first play of the sound counts the frames up to the loop end, and the sound keeps the places for its later plays.
- **Play by path**: `rkau_file_play` takes `rkau_file_play_desc` (path, load mode, bus, volume in decibels, loop, start position, fade in) and gives an instance. All zero but the path is a stream on the master bus at full volume. The path goes to the file or the stream interface of the host. The call loads the file on the game thread, so it can allocate; the audio thread does not. The library releases the file after its last instance. The priority is 128, and there is no instance limit.
- **Loop of a file by path**: the loop points of a WAV or an Ogg Vorbis file, or the whole file.
- **Errors of a play by path**: `RKAU_ERROR_FILE_READ` for a file that the host cannot open, `RKAU_ERROR_INVALID_FILE` for one in memory with no known audio, and `RKAU_ERROR_POOL_FULL`. A stream finds a bad file after its first read: the instance ends, and a diagnostic names the path. With no stream interface, the file plays with the load mode `compressed`, with a warning.
- **Length**: `rkau_instance_get_length` gives seconds of the file and a kind: exact, estimate or not known. Encoder silence does not count; pitch and loops do not change it. An MP3 stream with no frame count in its header gives an estimate from the file size and the first bit rate. A stream gives "not known" before its first blocks are there. The first play of an Ogg Vorbis stream reads the end of the file for its length, so it starts about one update later; later plays do not read it again.
- **Desktop streams**: `rkau_desktop_streams_create`, `rkau_desktop_streams_get_interface`, `rkau_desktop_streams_stop` and `rkau_desktop_streams_destroy`. One thread does the reads of all streams, in the order of the requests. The open of a file is on the game thread. The paths follow the rules of `rkau_desktop_files`. The stop waits for the read that runs, completes the waiting reads as failed, and takes no new ones. A context cannot be destroyed while one of its reads is not complete, so the order at the end is: close the audio device, stop the streams, destroy the context, destroy the streams, destroy the files.
- **ABI**: all of this is additions. No struct or function changes.
- **Later live streams**: the MP3 decoder takes bytes in order and needs no file size and no length, and "not known" is a length. So a later interface for a stream with no end can use both.
- **Order of the work**: MP3 in memory; MP3 streams; files by path and the length. The desktop streams touch no file of the core and can go at the same time.

## Testing Decisions

- A good test gives files to the public C API, renders into memory and compares the frames. It does not look at the inside of the decoder.
- The test files are generated tones, noise and sweeps, encoded with LAME and FFmpeg: constant and variable bit rate, mono and stereo, MPEG 1 and 2 sample rates, with and without a header. No test uses recorded music.
- Exact length: a file from a source of N samples gives N samples when its header tells the silence.
- Exact loop: a looped MP3 file, and an MP3 layer in a section, stay on the same frame as the WAV file, in each load mode and for both kinds of bit rate.
- Start position: exact in memory and for a stream with a constant bit rate; near for a stream with a variable one.
- Tags: a tag of more than 1 MB at the start, two tags, tags at the end, and a tag with a wrong size.
- Damage: bytes removed, bytes changed, junk between two frames, a file that ends in the middle of a frame, and a file with no frame.
- Files by path: each load mode and each format, two plays of one file, a file that is not there, the release of the memory after the end, and full pools.
- Length: each format and load mode, before and after the first blocks of a stream.
- The fuzz test gets MP3 files, with the address and undefined behavior sanitizers. The heap check proves that the decoder names no heap function, and the allocation check covers a render with MP3 voices.
- The desktop streams run with the thread sanitizer on Linux, and as normal tests on Windows and macOS: slow reads, a failed read, a full queue, and a stop while a read runs, with the destroy of the context after it.

## Out of Scope

- The title, the artist and the cover picture of a file.
- The length of a file that does not play.
- 3D position, game parameters and random variants for a file by path.
- A volume change of one instance, and a jump inside a sound that plays.
- MP3 Layer I and Layer II, and AAC.
- Live internet streams.
- A file watch for streamed files.

## Further Notes

- For music that loops, the documentation recommends Ogg Vorbis: it needs no count of the frames before the first play, and has no encoder silence.
- One MP3 decode call uses about 17 KB of stack on the audio thread. The documentation tells this for hosts with small thread stacks.
