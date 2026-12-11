// The random values of a new event instance: its variant, its volume and
// its pitch, drawn on the game thread
// (docs/adr/0009-random-values-from-one-seeded-pcg32.md).
#pragma once

#include "core/event_settings.hpp"
#include "core/event_store.hpp"
#include "core/random.hpp"
#include "core/resampler.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace rakit::audio {

// Picks the variant of a new instance of `event`, which has at least one
// variant, and keeps the pick state in `event`. A random draw happens only
// when there is more than one choice.
inline std::uint32_t pick_variant(Event& event, Random& random) noexcept {
    const std::uint32_t count = event.variant_count;
    std::uint32_t variant = 0;
    switch (event.settings.pick) {
    case PickMode::random:
        variant = count > 1 ? random.below(count) : 0;
        break;
    case PickMode::random_no_repeat:
        if (event.last_variant == Event::no_variant || count < 2) {
            variant = count > 1 ? random.below(count) : 0;
        } else {
            // A pick from the other variants: skip over the last one.
            variant = count > 2 ? random.below(count - 1) : 0;
            if (variant >= event.last_variant) {
                ++variant;
            }
        }
        break;
    case PickMode::sequence:
        variant = event.next_variant % count;
        event.next_variant = (variant + 1) % count;
        break;
    }
    event.last_variant = variant;
    return variant;
}

// A value from `range`: a random draw when the range is not one value.
inline double draw_in_range(const ValueRange& range, Random& random) noexcept {
    if (range.min == range.max) {
        return range.min;
    }
    // The rounding of the sum can go just past the end.
    return std::clamp(range.min + ((range.max - range.min) * random.unit()), range.min, range.max);
}

// The random values of one new instance.
struct PlayValues {
    std::uint32_t variant = 0;
    double volume_db = 0.0;
    double pitch_semitones = 0.0;
};

// Draws the values of a new instance of `event`, which has at least one
// variant, in this order: variant, volume, pitch.
inline PlayValues draw_play_values(Event& event, Random& random) noexcept {
    PlayValues values;
    values.variant = pick_variant(event, random);
    values.volume_db = draw_in_range(event.settings.volume_db, random);
    values.pitch_semitones = draw_in_range(event.settings.pitch_semitones, random);
    return values;
}

// The linear gain of a volume in decibels.
inline float gain_of_db(double volume_db) noexcept {
    constexpr double decibels_per_tenfold = 20.0;
    constexpr double tenfold = 10.0;
    return static_cast<float>(std::pow(tenfold, volume_db / decibels_per_tenfold));
}

// The step of the play position for each output frame, as a 32.32
// fixed-point number of frames of the sound: the rate of the sound over the
// output rate, times the pitch ratio, rounded down.
inline std::uint64_t position_step(std::uint32_t sound_rate, std::uint32_t output_rate,
                                   double pitch_semitones) noexcept {
    constexpr double semitones_per_octave = 12.0;
    const double ratio = std::exp2(pitch_semitones / semitones_per_octave);
    return static_cast<std::uint64_t>(std::floor(
        std::ldexp(static_cast<double>(sound_rate) / static_cast<double>(output_rate) * ratio,
                   static_cast<int>(position_fraction_bits))));
}

} // namespace rakit::audio
