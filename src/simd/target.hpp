// What the compiler and its target can do with SIMD instructions
// (docs/adr/0026-own-simd-layer.md). The files of src/simd/ know nothing
// about audio.
#pragma once

// The processor family. SSE2 is part of each x64 processor, and NEON is part
// of each ARM64 processor. The ARM64EC code of Windows gets none of them.
#if defined(__x86_64__) || (defined(_M_X64) && !defined(_M_ARM64EC))
#define RAKIT_SIMD_X64
#elif defined(__aarch64__) || defined(_M_ARM64)
#define RAKIT_SIMD_ARM64
#endif

// Each operation is one or a few instructions, so a call of it would cost more
// than the operation.
#ifdef _MSC_VER
#define RAKIT_SIMD_INLINE __forceinline
#else
#define RAKIT_SIMD_INLINE inline __attribute__((always_inline))
#endif

// The functions between BEGIN and END can use AVX2 and FMA instructions, and
// only they: the other functions of the file still run on each x64 processor.
// So GCC and Clang need no compiler option for one file. MSVC has no such
// limit for a part of a file: it accepts the intrinsics everywhere, and a file
// with loops over Avx2 is faster with the option /arch:AVX2.
#ifdef __clang__
#define RAKIT_SIMD_AVX2_BEGIN                                                                      \
    _Pragma("clang attribute push(__attribute__((target(\"avx2,fma\"))), apply_to = function)")
#define RAKIT_SIMD_AVX2_END _Pragma("clang attribute pop")
#elifdef __GNUC__
#define RAKIT_SIMD_AVX2_BEGIN _Pragma("GCC push_options") _Pragma("GCC target(\"avx2,fma\")")
#define RAKIT_SIMD_AVX2_END _Pragma("GCC pop_options")
#else
#define RAKIT_SIMD_AVX2_BEGIN
#define RAKIT_SIMD_AVX2_END
#endif
