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

// Picks the variant of a new instance from `set`, which has at least one
// variant, with `pick`, and keeps the pick state in `set`. A random draw
// happens only when there is more than one choice.
inline std::uint32_t pick_variant(SoundSet& set, PickMode pick, Random& random) noexcept {
    const std::uint32_t count = set.variant_count;
    std::uint32_t variant = 0;
    switch (pick) {
    case PickMode::random:
        variant = count > 1 ? random.below(count) : 0;
        break;
    case PickMode::random_no_repeat:
        if (set.last_variant == SoundSet::no_variant || count < 2) {
            variant = count > 1 ? random.below(count) : 0;
        } else {
            // A pick from the other variants: skip over the last one.
            variant = count > 2 ? random.below(count - 1) : 0;
            if (variant >= set.last_variant) {
                ++variant;
            }
        }
        break;
    case PickMode::sequence:
        variant = set.next_variant % count;
        set.next_variant = (variant + 1) % count;
        break;
    }
    set.last_variant = variant;
    return variant;
}

// The value at `place` in `range`: 0 for its start, 1 for its end.
inline double value_in_range(const ValueRange& range, double place) noexcept {
    // The rounding of the sum can go just past the end.
    return std::clamp(range.min + ((range.max - range.min) * place), range.min, range.max);
}

// The place in a range of a value with no random draw: the middle, when a
// reload makes a range of one value wider.
constexpr double middle_place = 0.5;

// A place in `range`: a random draw when the range is not one value.
inline double draw_place(const ValueRange& range, Random& random) noexcept {
    return range.min == range.max ? middle_place : random.unit();
}

// The random values of one new instance: its variant, and the places of its
// volume and its pitch in their ranges.
struct PlayValues {
    std::uint32_t variant = 0;
    double volume_place = middle_place;
    double pitch_place = middle_place;
};

// Draws the values of a new instance of `event` from `set`, which has at
// least one variant, in this order: variant, volume, pitch.
inline PlayValues draw_play_values(const Event& event, SoundSet& set, Random& random) noexcept {
    PlayValues values;
    values.variant = pick_variant(set, event.settings.pick, random);
    values.volume_place = draw_place(event.settings.volume_db, random);
    values.pitch_place = draw_place(event.settings.pitch_semitones, random);
    return values;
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
