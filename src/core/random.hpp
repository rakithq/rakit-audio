// The random values of a context: PCG32 (XSH RR), on the game thread only
// (docs/adr/0009-random-values-from-one-seeded-pcg32.md).
#pragma once

#include <cstdint>

namespace rakit::audio {

class Random {
  public:
    // The seed that a seed of 0 gives.
    static constexpr std::uint64_t default_seed = 0x853C49E6748FEA9BULL;

    // A generator with `seed`, or with default_seed for 0. The steps are
    // the ones of pcg32_srandom_r with a fixed stream.
    explicit Random(std::uint64_t seed) noexcept {
        next();
        state_ += seed == 0 ? default_seed : seed;
        next();
    }

    // The next value of 32 bits.
    std::uint32_t next() noexcept {
        constexpr std::uint64_t multiplier = 6364136223846793005ULL;
        constexpr unsigned xorshift = 18;
        constexpr unsigned shift = 27;
        constexpr unsigned rotation_shift = 59;
        constexpr std::uint32_t rotation_mask = 31;
        const std::uint64_t old = state_;
        state_ = (old * multiplier) + increment;
        const auto shifted = static_cast<std::uint32_t>(((old >> xorshift) ^ old) >> shift);
        const auto rotation = static_cast<std::uint32_t>(old >> rotation_shift);
        return (shifted >> rotation) | (shifted << ((0U - rotation) & rotation_mask));
    }

    // A value from 0 to `count` - 1, each with the same chance. `count` is
    // 1 or more.
    std::uint32_t below(std::uint32_t count) noexcept {
        // Values under the threshold would make the low results more
        // frequent, so they are skipped.
        const std::uint32_t threshold = (0U - count) % count;
        for (;;) {
            const std::uint32_t value = next();
            if (value >= threshold) {
                return value % count;
            }
        }
    }

    // A value from 0 to just under 1, in steps of 2^-24.
    double unit() noexcept {
        constexpr unsigned unused_bits = 8;
        constexpr double step = 1.0 / 16777216.0;
        return static_cast<double>(next() >> unused_bits) * step;
    }

  private:
    // The stream of PCG32_INITIALIZER. It must be odd.
    static constexpr std::uint64_t increment = 0xDA3E39CB94B95BDBULL;

    std::uint64_t state_ = 0;
};

} // namespace rakit::audio
