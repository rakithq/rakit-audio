// What the processor that runs the program can do.
#pragma once

#include "simd/target.hpp"

#include <array>
#include <cstdint>

#ifdef RAKIT_SIMD_X64
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

namespace rakit::simd {

// The instructions that a version of a loop uses.
enum class InstructionSet : std::uint8_t {
    // Only the ones that the compiler takes for plain C++ code.
    plain,
    // The base of each x64 processor.
    sse2,
    // AVX2 and FMA, which most x64 processors since 2013 have.
    avx2,
    // The base of each ARM64 processor.
    neon,
};

// The sets with vectors, the fastest one first.
inline constexpr std::array<InstructionSet, 3> vector_instructions = {
    InstructionSet::avx2,
    InstructionSet::sse2,
    InstructionSet::neon,
};

// True when the processor has the AVX2 and FMA instructions, and the
// operating system keeps their registers. It asks the processor itself, not
// the operating system.
[[nodiscard]] inline bool has_avx2() noexcept {
#ifdef RAKIT_SIMD_X64
    // The bits of the CPUID leaves 1 (ecx) and 7 (ebx) and of the register
    // XCR0 (Intel 64 and IA-32 Architectures Software Developer's Manual,
    // volume 1, section 14.7.1).
    constexpr int features_leaf = 7;
    constexpr unsigned fma_bit = 1U << 12U;
    constexpr unsigned osxsave_bit = 1U << 27U;
    constexpr unsigned avx2_bit = 1U << 5U;
    constexpr unsigned register_bits = 0x6U;
#if defined(_MSC_VER) && !defined(__clang__)
    std::array<int, 4> leaf{};
    __cpuid(leaf.data(), 0);
    if (leaf[0] < features_leaf) {
        return false;
    }
    __cpuid(leaf.data(), 1);
    const auto features = static_cast<unsigned>(leaf[2]);
    __cpuidex(leaf.data(), features_leaf, 0);
    const auto more_features = static_cast<unsigned>(leaf[1]);
#else
    std::array<unsigned, 4> leaf{};
    auto& [eax, ebx, ecx, edx] = leaf;
    if (__get_cpuid(1, &eax, &ebx, &ecx, &edx) == 0) {
        return false;
    }
    const unsigned features = ecx;
    if (__get_cpuid_count(features_leaf, 0, &eax, &ebx, &ecx, &edx) == 0) {
        return false;
    }
    const unsigned more_features = ebx;
#endif
    if ((features & fma_bit) == 0 || (features & osxsave_bit) == 0 ||
        (more_features & avx2_bit) == 0) {
        return false;
    }
#if defined(_MSC_VER) && !defined(__clang__)
    const auto registers = static_cast<unsigned>(_xgetbv(0));
#else
    // The intrinsic needs a compiler option, the instruction does not.
    // NOLINTBEGIN(misc-const-correctness): the instruction writes them.
    unsigned registers = 0;
    unsigned high_registers = 0;
    // NOLINTEND(misc-const-correctness)
    // NOLINTNEXTLINE(portability-no-assembler): there is no other way, see above.
    __asm__("xgetbv" : "=a"(registers), "=d"(high_registers) : "c"(0));
#endif
    return (registers & register_bits) == register_bits;
#else
    return false;
#endif
}

} // namespace rakit::simd
