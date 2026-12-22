# Coding conventions

These rules apply to the C++ code of each Rakit library: the core and the C
API layer in `src/`, and the tests in `tests/`. The public C header follows
[c-api-rules.md](c-api-rules.md). Each library has a copy of this file next to
`c-api-rules.md`.

In these rules, `rkxx_` is the prefix of the library (for example `rkui_` for
Rakit UI) and `RKXX_` is its macro prefix. `<library>` is the short name of
the library (for example `ui`).

## 1. Format

1. clang-format formats each C and C++ file with the settings in
   `.clang-format`. CI fails when clang-format would change a file. To check
   all files, run `scripts/check-format.sh`. To format one file, run
   `clang-format -i FILE`.
2. Other files follow `.editorconfig`.
3. CI and local checks use the same tool versions. See section 7.

## 2. Names

| Item | Style | Example |
| --- | --- | --- |
| Class, struct, union, enum, type alias | `PascalCase` | `HostAllocator` |
| Template parameter | `PascalCase` | `template <class T>` |
| Function, method | `snake_case` | `create_context()` |
| Variable, parameter | `snake_case` | `live_allocations` |
| Private or protected data member | `snake_case` and `_` at the end | `allocator_` |
| Field of a plain struct (all public) | `snake_case` | `struct_size` |
| Constant (`constexpr`, `const` at namespace scope) | `snake_case` | `live_magic` |
| Enum value | `snake_case` | `Error::out_of_memory` |
| Macro | `UPPER_CASE` with a prefix | `RKXX_VERSION`, `RAKIT_TEST_CONCAT` |
| Namespace | `lower_case` | `rakit::<library>` |
| File | `snake_case` | `host_allocator.hpp`, `host_allocator.cpp` |

1. A macro of the public C header starts with `RKXX_`. A macro of the shared
   build or test code starts with `RAKIT_`. Use a macro only when no C++
   feature can do the same work.
2. All C++ code of a library is in the namespace `rakit::<library>`. Test
   support code is in `rakit::test`.
3. An internal header starts with `#pragma once`. The public C header uses an
   include guard, because it must compile as C.
4. The name of a test case is a sentence about a behavior: `TEST_CASE("context
   create rejects a null description")`.
5. clang-tidy checks these names (`readability-identifier-naming` in
   `.clang-tidy`).

## 3. Language and standard library

1. The code is C++23. The build turns off exceptions and RTTI everywhere, so do
   not use `throw`, `try`, `catch`, `dynamic_cast` or `typeid`.
2. The core uses only the standard library headers that never allocate
   memory (see [ADR 0002](adr/0002-no-allocation-standard-library-and-std-expected.md)):

   - `<cstddef>`, `<cstdint>`, `<cstring>`, `<limits>`, `<bit>`
   - `<utility>`, `<type_traits>`
   - `<array>`, `<span>`, `<string_view>`
   - `<expected>`
   - `<new>`, for placement new only
   - `<algorithm>`, for the functions that do not allocate only. Do not use
     `std::stable_sort`, `std::stable_partition` or `std::inplace_merge`,
     because they can allocate.

   Rakit Audio adds two headers to this list
   ([ADR 0006](adr/0006-cmath-and-lock-free-atomic-in-the-core.md)):

   - `<cmath>`, for the math functions only (not the special math
     functions)
   - `<atomic>`, for lock-free types only. A `static_assert` with
     `is_always_lock_free` checks each `std::atomic` type that the core
     uses. Do not use `wait` or `notify`, because they can block.

   It also adds `<optional>`, for a value that can be missing with no error
   ([ADR 0024](adr/0024-start-position-and-loop-points.md)).

   The headers of the compilers with SIMD intrinsics and with the CPUID
   instruction are for the files in `src/simd/` only
   ([ADR 0026](adr/0026-own-simd-layer.md)).

   Do not use other headers in the core, for example `<vector>`, `<string>`,
   `<memory>`, `<functional>`, `<format>`, `<print>` or `<iostream>`.
3. The core gets all memory from the host allocator (c-api-rules.md, rule
   7.2). Containers that the core needs use the host allocator. The heap check
   test (`rakit_add_heap_check` in `cmake/RakitBuild.cmake`) fails when the
   library code calls `malloc`, `free` or the global `operator new` or
   `delete`.
4. The core has no global or static state that can change, and it does not
   call the operating system (c-api-rules.md, rule 7).
5. Test code and test support code can use more of the standard library, for
   example `printf`. A test host allocator can use `malloc`.
6. A function that does not throw is `noexcept`. With exceptions off, this is
   each function of the core. The `extern "C"` functions of the C API are the
   exception: the public C header declares them without `noexcept`, and a C++
   definition must have the same exception specification as its declaration.

## 4. Errors

1. A core function that can fail returns `std::expected<T, Error>`. When there
   is no value to return, it returns `std::expected<void, Error>`. Do not use
   `bool`, a null pointer or a special value to report an error, because the
   caller then cannot know the cause.
2. `Error` is a small `enum class` in the core of each library. It has one
   value for each error result code of the C API, for example
   `Error::out_of_memory` for `RKXX_ERROR_OUT_OF_MEMORY`.
3. Do not call `.value()`. It throws when there is no value, and with
   exceptions off the program stops. First check the result with `if (result)`
   or `result.has_value()`. Then use `*result` or `result.error()`.

   ```cpp
   const std::expected<Context*, Error> context = Context::create(allocator);
   if (!context) {
       return to_result(context.error());
   }
   use(*context);
   ```

4. The C API layer changes an `Error` to an `rkxx_result` in one function with
   a `switch` over all values. The `switch` has no `default`, so that the
   compiler warns when a new `Error` value has no result code.
5. A function that cannot fail returns its value directly.
6. Some results are not C API errors, for example a style value that the
   library ignores with a warning. A module reports them with
   `std::expected<T, Reason>`, where `Reason` is a small `enum class` of the
   module, for example `ValueResult`. Do not add these values to `Error`:
   `Error` has only the error result codes of the C API.

## 5. Comments

1. Write comments in simple technical English (ASD-STE100): short sentences,
   active voice, and one meaning for each word.
2. A comment tells why the code does something, or what a reader cannot see
   in the code. It does not repeat what the code says.
3. Only the public C header uses Doxygen tags (`@brief`, `@param`, `@return`).
   Each declaration in it has a Doxygen comment. Other files use plain `//`
   comments. CI does not run Doxygen.

## 6. clang-tidy

1. `.clang-tidy` turns on these check groups: `bugprone`, `cppcoreguidelines`,
   `misc`, `modernize`, `performance`, `portability` and `readability`. Each
   warning is an error. `tests/.clang-tidy` turns off more checks for test
   code. `src/desktop/.clang-tidy` turns off `cppcoreguidelines-no-malloc`
   for the desktop module, which gives memory from the C heap.
2. A check is turned off only when it fights low-level code or a rule in this
   file. Each turned-off check has a comment with the reason in the
   `.clang-tidy` file that turns it off.
3. A `NOLINT` comment names the check and gives a reason. Do not write a
   `NOLINT` with no check name.

   ```cpp
   // NOLINTNEXTLINE(misc-use-internal-linkage): external linkage keeps the call.
   ```

4. To run clang-tidy, make a build with Clang, then run
   `scripts/run-clang-tidy.sh BUILD_DIR`. CI runs it on the Linux Clang job.

## 7. Tools

`scripts/tools-requirements.txt` gives the versions of clang-format and
clang-tidy that CI uses. Install the same versions in a virtual environment:

```sh
python3 -m venv .venv
.venv/bin/pip install -r scripts/tools-requirements.txt
export PATH="$PWD/.venv/bin:$PATH"
scripts/check-format.sh
scripts/run-clang-tidy.sh build/clang
```

The scripts stop with an error when the tool version is not the version in
that file.
