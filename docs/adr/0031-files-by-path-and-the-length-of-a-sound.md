# 31. Files by path, and the length of a sound

Status: accepted (2026-12-26)

## Context

A game with a music player or a list of recordings does not know its files when
the sound designer writes the event files. It has a path and wants to hear the
file, and to show how long it is
([the spec](../specs/mp3-and-files-by-path.md)).

The library knows only sounds of event files: their load makes a list of sounds,
and the sounds stay in memory until the event file goes. A game could write an
event file for each path as text and load it. But a load is slow for this, the
path needs TOML escapes, the names of the events must not collide, and nothing
releases the file after its end.

The length has a problem of its own. A file in memory has a length that the load
finds. A stream sees only its first blocks:

- A WAV file has its length in the header.
- An Ogg Vorbis file has it only in its last page.
- An MP3 file has it in the header of the encoder, or nowhere.

## Decision

1. `rkau_file_play` takes a description that can grow (`struct_size`). A
   description of zeros with a path is a stream on the master bus at full volume.
   So 0 is the stream in `rkau_load_mode`, while the default of an event file is
   `compressed`: a file by path is most often long music.
2. **An instance as each other one.** The play gives a handle of the same pool,
   and the functions for event instances take it. It has the priority 128, no
   instance limit, no parameters and no 3D position. Its event is 0 in the
   notifications and in the debug data, where its name is the path.
   `RKAU_FADE_EVENT` stops it at once, because it has no `fade_out`.
3. **A list of its own.** The files by path are not in the list of the event
   files, so a file that both use is in memory two times. In return, a load, a
   reload or an unload of an event file changes no file by path, and the end of
   an instance touches no sound of an event.
4. **Release.** The first `rkau_context_update` after the end of its last
   instance releases a file. Plays with the same path and load mode at the same
   time share it. The library keeps no cache: a sound that plays often belongs in
   an event file. The places of a looped MP3 stream and the length of an Ogg
   Vorbis stream go with the file, so a later play finds them again.
5. **Changed files.** `rkau_file_changed` marks the file as old. The instances
   that play keep it, and the next play loads the new one.
6. **Errors.** A file that cannot open or has no known audio gives a result and an
   error in the diagnostics callback, and makes no instance. A stream reads
   nothing in the call, because the reads of the host can take long: it only
   checks, at each play, that the host can open the file. A bad stream ends its
   instance, with a warning that names the path. This is now true for each
   stream, also for one of an event and for a read that fails in the middle of the
   sound: a sound that stops with no reason is hard to find. This changes point 12
   of [ADR 0030](0030-mp3-streams.md). A start position after the end of the
   sound is no error and gives no warning.
7. **No stream interface.** The file then plays with the load mode `compressed`,
   with a warning, as an event does. For a load mode with no interface at all, the
   call gives `RKAU_ERROR_INVALID_ARGUMENT`.
8. **Where the call is allowed.** On the game thread, also in a notification
   callback, so that a music player starts the next file when one ended. It is not
   allowed in a stream callback, in a plug-in callback, in `release` of the file
   interface and in the diagnostics callback of a load, because the library
   changes its lists there.
9. **The length has a kind.** `rkau_instance_get_length` gives the seconds of the
   whole file and tells if they are exact, an estimate or not known. A number with
   no kind would be wrong for some files, and the game could not see it. "Not
   known" is a result and not an error: each stream has it before its first
   blocks. The function works for each instance, also for one of an event.
10. **Ogg Vorbis streams.** The first play reads the end of the file and looks for
    its last page, before the sound starts. So it starts about one update later.
    The sound keeps the length for its next plays, with the file size and the
    serial number of the stream: another file under the same path gives a new
    search. When the file does not end with the last page of its sound, for
    example after a copy that stopped, the length is an estimate. For a play of the
    whole file, the search stops after about 128 KiB from the end: the sound then
    plays, its length is not known, and later plays do not search again. A start
    position or loop points need the length, so their search has no such limit.
11. **MP3 streams.** The length is exact when the header of the encoder fits the
    file, when the first blocks have the whole file, or when a loop counted all
    frames. The size of the file alone never proves a length, also with one bit
    rate in the first frames. So all other files give an estimate: the size of
    the audio, divided by the mean size of the first frames. This is the bit rate
    of the first frames for a constant bit rate, and better than the bit rate of
    one frame for a variable one.

The options for the length of an Ogg Vorbis stream were: "not known", which is
the usual format for game music and would make the function useless there; a read
of the end while the sound already plays, which needs memory for one more read in
each stream; and the read before the start.

## Consequences

- A game plays a file with one call and gets its length with one more. Both are
  additions to the C API.
- A short sound that plays often by its path loads each time. The guide tells to
  use an event file.
- A file in memory loads in the call, on the game thread. The decoded mode of a
  long file takes noticeable time.
- The first play of each Ogg Vorbis stream starts about one update later, also
  for an event.
- A stream that was silent about its error gives a warning now. A game that
  counts warnings sees more of them.
- An estimate can be far off for an MP3 file with a variable bit rate and no
  header. The kind tells the game not to show it as right.
- A later interface for a stream with no end can use the kind "not known".
