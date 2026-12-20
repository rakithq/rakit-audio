# C API rules

Each Rakit library has a stable C API. The C API is the contract with hosts
(game engines) and with language bindings (C#, Rust, Lua, Python). A C++ API,
if a library has one, is a convenience layer over the same core.

These rules apply to the public headers in `include/`: the main header
`include/rakit_<name>.h` and the headers of optional parts (rule 1.1). CI
checks the headers with a C11 host program and with the ABI check
(`scripts/abi-check.sh`).

In these rules, `rkxx_` is the prefix of the library (for example `rkui_` for
Rakit UI) and `RKXX_` is its macro prefix.

## 1. Header

1. One main public header per library. The library can add a header for an
   optional part (for example `rakit_<name>_debug.h`), with the same
   `RKXX_API` macro. An optional part that is a library of its own (for
   example the desktop helpers) has its own export macro,
   `RKXX_<PART>_API`, because a shared build exports it from its own
   library. Each header compiles as C11 and as C++ with no warnings
   at the project warning level, and the C11 host program includes it.
2. The main header includes only `<stddef.h>` and `<stdint.h>`. A header
   for an optional part includes only the main header.
3. All declarations are inside `extern "C"` for C++.
4. Each exported function has the `RKXX_API` macro, or the macro of its
   optional library (rule 1.1).
5. Macros that a C++ host can expand use `RKXX_U32(x)` (or a similar helper)
   for casts, not C-style casts, so that `-Wold-style-cast` stays quiet.
6. Each declaration has a Doxygen comment (`@brief`, `@param`, `@return`).
   The rest of the code uses plain comments (docs/coding-conventions.md,
   section 5).

## 2. Names

1. Functions, types and enum values start with the library prefix:
   `rkxx_context_create`, `rkxx_context_desc`, `RKXX_OK`.
2. Names are `snake_case`. Macros and enum values are `UPPER_CASE`.
3. Functions are named `rkxx_<object>_<verb>`: `rkxx_context_create`,
   `rkxx_context_destroy`.
4. Pointer arguments that the function writes are named `out_<name>`.

## 3. Types

1. Use only fixed-width integers (`int32_t`, `uint32_t`, `uint64_t`, ...),
   `float`, `double`, `size_t` for byte sizes and alignments, pointers, and
   POD structs.
2. Do not use `bool`, `enum` types, `long`, `int` or `char` (except
   `const char*` for UTF-8 text) in the ABI. An enum-like type is a
   `typedef int32_t` or `typedef uint32_t` with `enum` constants, so that its
   size is fixed on all compilers.
3. Text is UTF-8. A string argument has a pointer and a length
   (`const char* text, size_t text_length`). The library does not need a
   terminating zero.
4. Long-lived objects are opaque pointers (`typedef struct rkxx_context
   rkxx_context;`). Objects that a context owns (documents, elements, ...) are
   64-bit handles with a generation count, so that a stale handle gives an
   error, not a crash.

## 4. Structs

1. A struct that can grow in a later version starts with
   `uint32_t struct_size`. The host sets it to `sizeof(the struct)`.
2. New fields go only at the end of such a struct.
3. The library accepts each size from the first released size to its own
   size. It reads only the fields that the given size covers, and uses zero
   for the other fields. A size outside that range gives
   `RKXX_ERROR_INVALID_STRUCT_SIZE`.
4. A struct that can never change (for example a set of callbacks that is
   complete) has no `struct_size`. Its comment says that it is frozen.
5. A description struct for a create call also has `uint32_t version`, set by
   the host to `RKXX_VERSION`. It comes right after `struct_size`.

## 5. Functions and errors

1. Each function that can fail returns `rkxx_result` (`int32_t`).
   `RKXX_OK` is zero. Error codes are positive.
2. Output goes through pointer arguments. On failure, the function writes a
   null or zero value to each output, when the output pointer is not null.
3. A function never aborts or throws because of a host mistake. It returns
   `RKXX_ERROR_INVALID_ARGUMENT`.
4. A destroy function accepts a null pointer and does nothing.
5. `rkxx_get_version()` and `rkxx_get_build_options()` return `uint32_t`
   directly. They are the only functions that do not return a result code,
   because they cannot fail.

## 6. Callbacks

1. A callback is a function pointer plus a `void* user_data`. The library
   gives `user_data` back as the first argument.
2. The library calls a callback only during a call from the host, on the
   thread of that call.

## 7. Memory and threads

1. The library does not use global state. A host can make more than one
   context.
2. The library gets all memory from the host allocator in the context
   description, with a memory tag for each allocation. It does not call
   `malloc`, `new` or OS functions in the core.
3. A context has two thread roles ([ADR 0005](adr/0005-two-thread-roles-and-lock-free-shared-state.md);
   this replaces the family rule "one thread uses a context at a time"):
   - The game thread calls all functions, except the two below, from one
     thread at a time.
   - The audio thread calls only `rkau_context_render`, from one other
     thread at a time. It can run at the same time as calls on the game
     thread.
   - Any thread can call `rkau_stream_read_complete`.

   One thread can use many contexts. The game thread and the audio thread
   share only fixed-size, lock-free state, and the audio thread never waits
   or allocates.

## 8. Versions

What each part of the version promises is in
[ADR 0003](adr/0003-semantic-versioning.md).

1. `RKXX_VERSION_MAJOR`, `RKXX_VERSION_MINOR` and `RKXX_VERSION_PATCH` in the
   header are the one place that holds the version. CMake reads them.
2. `RKXX_MAKE_VERSION` packs a version into 32 bits: 10 bits major, 10 bits
   minor, 12 bits patch.
3. A host built with header version H can use library version L when:
   - the major versions are equal, and
   - for major version 0: the minor versions are equal;
   - for major version 1 and later: the minor version of H is not more than
     the minor version of L.
4. A create call checks the version in its description and returns
   `RKXX_ERROR_VERSION_MISMATCH` when the rule above is false.

## 9. ABI changes

1. CI builds the shared library at the base commit and at the new commit and
   compares them with `abidiff`. An addition (a new function, a new constant)
   passes. A new member at the end of a struct that starts with
   `struct_size` (rule 4) is an addition too, when the library takes the
   struct only through a pointer: `scripts/abi-structs.py` gives `abidiff` a
   suppression for these structs and checks that their old members keep
   their names, offsets and types. Any other change (a removed or changed
   function, a changed struct or type, a removed or renamed library) fails.
2. To make a planned break, mark a commit as breaking the Conventional Commits
   way (`feat(ui)!: ...` or a `BREAKING CHANGE:` footer) and change the
   version as rule 8 needs: a new major version or, before 1.0, a new minor
   version. CI then reports the break but does not fail. If the version did
   not change, CI fails.

## 10. Build options

A build option is a choice that changes the compiled library but not its C
API, for example a decoder that a build can leave out. Settings that a host
gives at run time (the allocator, pool sizes, a sample rate) are fields of a
create description, not build options.
[ADR 0020](adr/0020-build-options-and-user-config-header.md) tells why the
options work this way.

1. An option is a macro `RKXX_<NAME>` with a value: 0 or 1, or a named value
   `RKXX_<NAME>_<VALUE>`. `src/rkxx_build_options.h` defines each option,
   so the code reads its value with `#if`, never with `#ifdef`. GCC and
   Clang builds use `-Wundef`, so an option with no value (a misspelled
   name, or a file that does not include the header of the options) is an
   error, not a silent 0.
2. `src/rkxx_build_options.h` holds all options. Its name has the prefix of
   the library, so that a `build_options.h` of the user on the include path
   cannot take its place. Each source file that reads an option includes it
   first. The header includes the user config file, then
   takes the CMake values, then sets the defaults, then checks each value: an
   unknown value stops the build with `#error`.
3. A build with another build system sets `RKXX_USER_CONFIG` to the name of
   its own file (`-DRKXX_USER_CONFIG='"my_config.h"'`).
   `config/rakit_<name>_config_example.h` lists all options with their
   values and defaults.
4. Each option has a CMake option `RAKIT_<NAME>_<OPTION>`. CMake gives its
   value on the command line as `RKXX_CMAKE_<OPTION>`, not in a generated
   file. With the CMake files of the library, the CMake option is the only
   way to set an option: if the user config file sets it too, the build stops
   with `#error`.
5. An option never changes the C API or the ABI. The public headers never
   read an option, an `RKXX_CMAKE_<OPTION>` or `RKXX_USER_CONFIG`. A build
   without a feature keeps all functions and structs: a function of the
   missing feature gives an error or a "not available" result.
   `scripts/check-build-options.sh` checks the headers, and the CI step
   "Compare ABI of the build options" (`scripts/abi-check.sh --options`)
   compares the default build with the `abi-options` preset, which sets each
   option to a value that is not its default.
6. `rkxx_get_build_options()` gives an `RKXX_BUILD_OPTION_<NAME>` bit for
   each option value that changes what the library can do, so that a host or
   a language binding can check a prebuilt library.
7. Options are part of the version promise (rule 8): a new option or a new
   value is a feature. A removed or renamed option or value, or a new
   default, is a breaking change.
8. `tests/foreign_build` builds the library as another build system does: a
   plain list of the source files and `tests/foreign_build/user_config.h`,
   which sets each option to a value that is not its default. Its test checks
   the result of `rkxx_get_build_options()`.

To add an option:

1. Add it to `src/rkxx_build_options.h`, in this form:

   ```c
   /* RKXX_FEATURE: 1 builds the feature, 0 leaves it out. Default: 1. */
   #ifdef RKXX_CMAKE_FEATURE
   #ifdef RKXX_FEATURE
   #error "RKXX_FEATURE: set the CMake option RAKIT_XX_FEATURE, not RKXX_USER_CONFIG"
   #endif
   #define RKXX_FEATURE RKXX_CMAKE_FEATURE
   #endif
   #ifndef RKXX_FEATURE
   #define RKXX_FEATURE 1
   #endif
   #if RKXX_FEATURE != 0 && RKXX_FEATURE != 1
   #error "RKXX_FEATURE must be 0 or 1"
   #endif
   ```

   The first `#error` names the CMake option in this form:
   `scripts/check-build-options.sh` reads it.
2. Add the CMake option, and give its value to each target that compiles a
   file that reads the option:
   `target_compile_definitions(<target> PRIVATE RKXX_CMAKE_FEATURE=...)`.
3. If the option changes what the library can do, add an
   `RKXX_BUILD_OPTION_FEATURE` bit to the main header and set it in
   `rkxx_get_build_options()`.
4. Add the option to `config/rakit_<name>_config_example.h`, with its values
   and its default.
5. Set the value that is not the default in
   `tests/foreign_build/user_config.h`, in the `abi-options` preset, and in
   the expected bits of the foreign build test. Add a CI job or test that
   builds and tests the library with that value. Add tests that a value from
   CMake and from the user config file, and an unknown value, stop the build
   (the foreign build test can compile only the header for them).
6. Tell the option in `README.md`.
