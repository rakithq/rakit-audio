# 29. Desktop streams with one read thread

Status: accepted (2026-12-25)

## Context

A sound file with the load mode `stream` comes from the disk while it plays,
through the stream interface of the game (`rkau_stream_interface`). The library
gave a file interface for desktop games (`rkau_desktop_files`), but no stream
interface, so each game had to write one. This is not easy to do well:

- A read can wait: a hard disk that sleeps, a network folder, a virus
  scanner. A read on the game thread then stops the game for that time.
- A read on another thread needs a queue, a completion from that thread, and an
  end that is safe. `rkau_context_destroy` gives `RKAU_ERROR_INVALID_ARGUMENT`
  and does nothing while a read is not complete
  ([ADR 0005](0005-two-thread-roles-and-lock-free-shared-state.md)). So a game
  that quits in the middle of a read cannot destroy its context.
- Windows needs UTF-16 names, and the right sharing, so that a sound designer
  can save a music file while it plays.

Options:

- A. Read in the call of the library, on the game thread. It needs no thread,
  but a slow disk stops the game.
- B. One read thread for each stream. A slow file delays only its own stream,
  but 16 streams need 16 threads that nearly always wait, and their reads
  compete for the same disk.
- C. One read thread for all streams.
- D. No helper: the game writes the interface, as before.

## Decision

Option C, in the desktop module: `rkau_desktop_streams`. The core does not
change, and the library still starts no thread for a game that does not create
desktop streams.

1. `rkau_desktop_streams_create` starts one thread. It does the reads of all
   streams in the order of the requests. When the thread cannot start, the
   function gives `RKAU_ERROR_OUT_OF_MEMORY`. `std::thread` throws in that
   case, which stops a program with no exceptions. So a small class starts the
   thread with the functions of the operating system
   (`src/desktop/thread.hpp`).
2. The queue has a lock and a condition variable. The audio thread never comes
   here: it only sees the completion, which is one atomic operation. The thread
   sleeps while no read waits, and it holds no lock during a read or a
   completion.
3. The queue has 256 places, in memory from the create call. A stream has at
   most one read for each block of its ring, and one for the end of its file.
   With the default settings, these are 16 * (4 + 1 + 1) = 96 reads, so two such
   contexts fit. With a full queue, a read gives `RKAU_ERROR_POOL_FULL`. This
   loses nothing: the context asks again at its next update.
4. `open` and `close` stay on the game thread, because the library needs the
   size of the file at once. Only regular files open. A pipe or a device could
   block a thread for ever.
5. A read gives its offset to the operating system (`pread`, or `ReadFile` with
   an offset), so there is no file position and no second buffer. On Windows,
   the file opens with all kinds of sharing. Other programs can then write into
   an open file, delete it, or give another file its name, as on Linux. One
   thing still fails there: the move of a new file over the open one in one step
   (`MoveFileEx`).
6. A read that does not give all of its bytes is a failed read, also when the
   file got shorter after its open. It ends the sound.
7. `rkau_desktop_streams_stop` ends the thread before the game destroys its
   context. It waits for the read that runs, completes the reads that wait as
   failed with no more work of the disk, and lets the streams open no more
   files. A read after the stop also completes as failed, inside the `read`
   call. An error of that call would mean "not now": the context would ask again
   at each update, and a looped sound would never end. Without the stop, the
   game would need to try the destroy again until the thread did all reads that
   wait. The destroy of the streams cannot do this work: the context closes its
   files through the streams, so the streams must live longer than the context.
   The stop ends the streams of all contexts that use them, so contexts that do
   not end together need desktop streams of their own.
8. The paths follow the rules of the desktop files, with the same code. The
   file watch does not watch the files of streams: each play opens its file
   again.
9. The queue and the thread are a module of their own
   (`src/desktop/read_thread.hpp`), which gets its read function and its
   completion function. So the tests can hold a read and look at each step, with
   no sleep.
10. These files are not family files ([ADR 0021](0021-desktop-helpers-as-family-files.md)):
    only this library reads streams.

## Consequences

- A desktop game gets streams with three more calls. The stream interface does
  not change, so a game with a package file still writes its own one.
- One slow read delays the reads of all streams. The blocks ahead
  (`rkau_context_desc.stream_blocks_ahead`) must hold the sound for that time.
- The open of a file on a slow disk can still delay the game thread.
- A stop waits for the read that runs. The operating system decides how long
  that takes, for example for a network folder that is gone.
- `rakit::audio_desktop` now links with the thread library of the system
  (`Threads::Threads` in CMake).
