# 21. Desktop helpers as family files

Status: accepted (2026-12-20)

## Context

A Rakit library can have a desktop module: optional helpers for a game on
Windows, Linux or macOS. It is the only module of the library that calls the
operating system. Rakit UI and Rakit Audio each have one:

- a default file interface that reads a whole file from a UTF-8 path,
- a file watch for hot reload: it records the time of the last change and the
  size of each file at its read, polls them, and reports a change after it
  stays the same for 100 ms.

Each library had its own copy of this code. The two copies had the same idea,
but a fix in one copy did not go into the other, and nothing found a
difference. A third library would make a third copy.

Options:

- A. Keep a copy in each library.
- B. Make a separate desktop library. Each Rakit library that wants hot reload
  then needs one more package, an adapter for its own file interface, and one
  more release.
- C. Share the generic desktop code as family files (ADR 0004): one source in
  [rakit-template](https://github.com/rakithq/rakit-template), a copy in each
  library, and the drift check.

SDL3 stays the desktop layer for the window, input, gamepad and audio device.
The desktop module does not replace it.

## Decision

Option C.

1. The generic desktop code is family files in `src/desktop/`:
   - `native_path.hpp`, `native_path.cpp`: a UTF-8 path as the operating
     system takes it (UTF-16 on Windows), and binary open for read and write.
   - `file_system.hpp`, `file_system.cpp`: read a whole file, and the file
     stamp (time of the last change and size).
   - `watch_list.hpp`, `watch_list.cpp`: the watch list. It records a path at
     each read, polls the stamps, and gives each change that stayed the same
     for 100 ms to a callback. A record of a path that the list already has
     either takes the new state or keeps the old one: the library chooses.
     (Amended 2026-12-20: a record of a path that the list already has always
     keeps the old state, and the choice is gone. When that record gets another
     state and the file then goes back to the old state, the poll reports a
     change too. With "take the new state", a new document of Rakit UI that
     read a changed style sheet before the poll hid the change, and the
     documents with the old style sheet did not reload. Rakit Audio already
     kept the old state: only a return to the old state after a read of
     another state is new.)
     The callback can stop the poll, and the next poll goes on at the next
     file. A library can give its own stamp function, for example for a root
     folder in front of the paths.
2. The family files have no library name and no library type. They report
   errors with their own `FileError`, and each library changes it to its own
   result codes.
3. The family files put their code in the namespace `RAKIT_DESKTOP_NAMESPACE`.
   Each library sets it in `src/desktop/namespace.hpp`, for example
   `rakit::ui::desktop` and `rakit::audio::desktop`. This file is not a family
   file. A game that links two static Rakit libraries gets two copies of the
   desktop code. With one shared namespace, the link fails, or the linker keeps
   one copy for both libraries when the copies are different versions. The
   macro is in a header, not a compiler option, so a build with another build
   system needs no extra definition.
4. Each library keeps its own public desktop API and its own adapter: the file
   interface struct of the library and the call that reloads the changed
   files. Code that only one library needs stays in that library (for example
   the WAV file writer of Rakit Audio).
5. No core file includes a desktop header. `scripts/check-desktop-includes.sh`
   finds a break of this rule, and a CTest test runs it on the library.
6. The tests of the family files (`tests/desktop/file_system_tests.cpp`,
   `tests/desktop/watch_list_tests.cpp`) and the temporary folder of the tests
   (`tests/support/temporary_folder.hpp`) are family files too. The watch list
   tests give fake file states and fake times, so that they need no wait.
7. In Rakit Audio, the target `rakit_audio_desktop` has the family files,
   the adapter (`src/desktop/files.cpp`, `src/desktop/watch.cpp`), the WAV
   file writer, the clock, and the public desktop API
   (`rakit_audio_desktop.h`), which does not change. The watch keeps the
   state of the first read at a second read of a file: a load can be for a
   part of the context only, for example one of two events that use the
   file, so the change must still be reported.

## Consequences

- One source to fix (the template), and the drift check finds an old copy in a
  library. A fix goes into the template first (ADR 0004).
- A library with a desktop module needs no other Rakit package. The cores stay
  fully independent, and the public desktop APIs do not change.
- The watch polls: it reads one file stamp for each recorded file in each
  poll, and it uses no file change notices of the operating system. Look
  again when this cost shows in a profile with many watched files.
- Not in this decision: threads, a clock, allocator helpers, a stream reader
  thread, and window or input code. (Amended 2026-12-25: Rakit Audio now has a
  stream reader thread in its desktop module, as code of this library and not as
  family files, see
  [ADR 0029](0029-desktop-streams-with-one-read-thread.md).)
- Option B stays possible later, for example if the family files become
  large, or if other people want the desktop code without a Rakit library.
  The list of family files shows what to move.
