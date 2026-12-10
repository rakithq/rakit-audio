# 2. Use only the standard library that does not allocate, and report errors with std::expected

Status: accepted (2026-12-04)

## Context

The core of each Rakit library is console-safe: it gets all memory from the
host allocator, and it builds with exceptions and RTTI off (c-api-rules.md,
rule 7, and ADR 0001). Game hosts must see and control each allocation.

Much of the C++ standard library allocates memory with the global
`operator new`: containers, `std::string`, `std::function`, smart pointers,
`<format>` and streams. A custom allocator or `std::pmr` can send these
allocations to the host, but the allocations stay hard to see in the code,
and `std::pmr` adds virtual calls.

With exceptions off, a core function must report an error in its return
value. A `bool` or a null pointer does not tell the cause. A result code with
an output parameter tells the cause, but the caller can forget to check it and
read the output. C++23 has `std::expected<T, E>`: it holds a value or an
error, it does not allocate, and it needs no exceptions when the code checks
it before use.

## Decision

1. The core uses only the standard library headers that never allocate:
   `<cstddef>`, `<cstdint>`, `<cstring>`, `<limits>`, `<bit>`, `<utility>`,
   `<type_traits>`, `<array>`, `<span>`, `<string_view>`, `<expected>`,
   `<new>` (placement new only) and the functions of `<algorithm>` that do not
   allocate. Containers that the core needs are written for the host
   allocator.
2. A core function that can fail returns `std::expected<T, Error>`, or
   `std::expected<void, Error>` when it has no value. `Error` is an
   `enum class` in the core with one value for each error result code of the
   C API. The C API layer changes `Error` to the result code with a `switch`.
   The code never calls `.value()`.

docs/coding-conventions.md, sections 3 and 4, gives the full rules.

## Consequences

- Each allocation of the core goes through the host allocator, so the heap
  check test can find each other allocation.
- The libraries need their own small containers. A later ticket adds them.
- An error carries its cause from the core to the C API, and the compiler
  warns when an `Error` value has no result code.
- `std::expected` sets the minimum compilers: GCC 13 (libstdc++ 12), Clang 19
  with libstdc++ (Clang 18 does not have the C++20 concepts that libstdc++
  needs for `<expected>`), Apple Clang 15 and MSVC 2022 17.3. CI builds with
  GCC 14, Clang 19, the Apple Clang of macOS 15 and the MSVC of Windows
  Server 2025.
- `.value()` throws when there is no value. With exceptions off, that stops
  the program, so a review must reject each call to it.
