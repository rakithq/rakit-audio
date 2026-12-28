# Threads

A context of Rakit Audio has two thread roles
([adr/0005-two-thread-roles-and-lock-free-shared-state.md](adr/0005-two-thread-roles-and-lock-free-shared-state.md)).
The library makes no threads and uses no locks: the game gives the threads. The
one exception is an optional desktop helper, `rkau_desktop_streams_create`, which
starts one thread for the reads of streams.

| Role | Calls | Rules |
| --- | --- | --- |
| Game thread | All functions of the context except `rkau_context_render`. | One call at a time. |
| Audio thread | Only `rkau_context_render`. | One call at a time. It can run at the same time as the game thread. It never waits and never allocates. |
| Any thread | `rkau_stream_read_complete`. | Also at the same time as other calls. |

The two roles share only lock-free queues and atomic values. A play, a stop
or a change of a value goes into a command queue in the game thread call,
and the audio thread reads the queue at its next render. So a change starts
at the next `rkau_context_update` and is heard at the next render after it.

## Where each role runs

- **With an audio device.** The device callback is the audio thread. The
  SDL3 backend adapter (`rakit_audio_sdl3.h`) calls `rkau_context_render`
  from the callback of an SDL3 audio stream. Open one device for each
  context: two devices would render on two threads. Close the device before
  you destroy the context.
- **Offline.** One thread can have both roles: call `rkau_context_update`,
  then `rkau_context_render`, in turn. Tests and tools that write WAV files
  do this; see the [C API guide](c-api.md#the-game-loop).
- **More than one context.** Contexts share nothing. Each one has its own
  two roles, so two contexts can render on two threads at the same time.

## Callbacks

The callbacks of the game run on the game thread, inside a call of the
context:

- The file interface and the diagnostics callback run in a load, in
  `rkau_file_play` and in `rkau_file_changed`. The diagnostics callback also
  runs in `rkau_context_update`, for a stream that cannot play. The `release`
  function of the file interface also runs when the library frees a file: in
  `rkau_context_update` for a sound that nothing uses any more, and in
  `rkau_context_destroy`. A play by path or a load is refused there.
- The notification callback runs in `rkau_context_update`.
- The stream interface runs in `rkau_event_file_load`, `rkau_file_play`,
  `rkau_file_changed`, `rkau_context_update` and `rkau_context_destroy`.

Two exceptions run on the audio thread, in `rkau_context_render`: the clocks
(`rkau_context_desc.clock` and the one of the debug tools) and the audio
functions of plug-ins (see
[plug-ins on the audio thread](#plug-ins-on-the-audio-thread)). They must
not wait or allocate.

A callback must not call a function that would change what the call does:

- The diagnostics callback cannot load files or destroy the context.
- The notification callback can play and stop sounds, but cannot update,
  load or destroy. A play in it starts at the next update.
- The stream interface can call the functions that only read, and
  `rkau_bus_set_paused`, `rkau_bus_set_volume`, `rkau_snapshot_set_active`,
  `rkau_context_set_mono` and `rkau_context_set_output_delay`. A play, a stop (also of the music), an end of a loop, a
  pause of an instance, a load, an update or a destroy from it gives
  `RKAU_ERROR_INVALID_ARGUMENT`.
- Plug-in callbacks get no context, and a call that loads, plays, stops,
  updates or destroys gives `RKAU_ERROR_INVALID_ARGUMENT`.

Each header tells which functions a callback can call.

## Plug-ins on the audio thread

The `process` function of an effect plug-in, and the `seek` and `decode`
functions of a decoder plug-in, run on the audio thread. They must not wait,
lock or allocate. A plug-in gets its memory in its calls on the game thread.
The game thread also calls `seek` and `decode`: at the load in the decoded
mode, and in `rkau_context_update` for a stream, to find its first bytes and to
keep the start of the part after its loop. So `decode` can run on the two
threads at the same time, with different voice memory.
See [plug-ins](plugins.md).

## The stack of the audio thread

`rkau_context_render` needs the most stack when it decodes an MP3 file: about
17 KB for one decoder call, and the calls of many voices do not add up. A game
that makes the audio thread itself must give it enough stack for this. The
threads of an audio device have much more on desktop systems.

## Streams on a thread of the game

The stream interface lets a game read stream files on its own thread for
file reads, so that a slow disk does not stop the game thread:

1. `open` and `close` run on the game thread, in `rkau_event_file_load`,
   `rkau_file_play`, `rkau_file_changed`, `rkau_context_update` and
   `rkau_context_destroy`.
   Open files fast.
2. `read` runs on the game thread too. It gives the read to the file thread
   and returns `RKAU_OK` at once. The buffer of the read stays valid until
   the read is complete.
3. The file thread reads the bytes into the buffer, and then calls
   `rkau_stream_read_complete` with the result and the size. This only sets
   an atomic value, so any thread can call it.
4. When `read` cannot take a read now, it returns another result, and does
   not complete it: the library asks again at a later update.

The library asks for the next block only in `rkau_context_update`. So the
blocks ahead (`rkau_context_desc.stream_blocks_ahead` blocks of
`stream_block_size` bytes) must hold the sound until the next update and
the read: when a read is late, the stream plays silence until it is
complete, and `rkau_debug_get_counters` counts an underrun. Destroy the
context only when all reads that the game took are complete.

The [C API guide](c-api.md#streams) has a stream interface that reads at
once in `read`, which is also allowed.

## Streams on the read thread of the desktop helpers

`rkau_desktop_streams` is a stream interface with such a thread, for files on
the disk
([adr/0029-desktop-streams-with-one-read-thread.md](adr/0029-desktop-streams-with-one-read-thread.md)):

- `rkau_desktop_streams_create` starts one thread. It does the reads of all
  streams, and of all contexts that use them, in the order of the requests. It
  sleeps while no read waits.
- `open` and `close` run on the game thread. `read` puts the read into a queue
  and returns at once. The audio thread never waits for this queue.
- The queue has room for 256 reads. When it is full, the context asks again at
  its next update.
- `rkau_desktop_streams_stop` ends the thread: it waits for the read that runs,
  and the reads that wait fail. Call it on the game thread, but not from a stream
  callback. After it, each new read fails at once, so the sounds of the streams
  end. This is true for all contexts that use the streams: contexts that do not
  end together need desktop streams of their own, each with its own thread.

## Stop and destroy

1. Stop the audio thread: close the audio device, or stop the calls of
   `rkau_context_render`.
2. Complete all stream reads that the game took. With the desktop streams, call
   `rkau_desktop_streams_stop`. While a read is not complete,
   `rkau_context_destroy` gives `RKAU_ERROR_INVALID_ARGUMENT` and does nothing.
3. Call `rkau_context_destroy` on the game thread. It closes the open streams.
4. Destroy what the context used: the desktop streams, then the watch and the
   file interface, and the plug-in data.
