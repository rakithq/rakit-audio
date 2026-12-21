// The helpers of the tests of the end of a loop: plays that end their loop, and
// what they must give.
#pragma once

#include "golden_audio.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "range_context.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace rakit::test {

// The frames of the file that a play from its start gives, when the game ends
// the loop after `ended` frames and the pass that plays then is the last one:
// the ending follows it, and then silence up to `frames` frames.
inline std::vector<float> played_to_end(const std::vector<float>& whole, const PlayedLoop& loop,
                                        std::size_t ended, std::size_t frames) {
    std::vector<float> samples;
    std::size_t frame = 0;
    for (std::size_t count = 0; count < frames; ++count) {
        const bool inside = (frame * 2) + 1 < whole.size();
        samples.push_back(inside ? whole[frame * 2] : 0.0F);
        samples.push_back(inside ? whole[(frame * 2) + 1] : 0.0F);
        ++frame;
        if (frame == loop.end && count + 1 <= ended) {
            frame = loop.start;
        }
    }
    return samples;
}

// Plays "sound" from its start and ends its loop after `ended` frames. Gives
// the frames of the whole play and some more, and checks that it ends.
inline std::vector<float> play_and_end(const RangeContext& range, std::size_t ended,
                                       std::size_t frames) {
    const rkau_instance instance = range.play_at(0.0);
    std::vector<float> played = range.render(ended);
    CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
    range.update();
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    const std::vector<float> rest = range.render(frames - ended);
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    played.insert(played.end(), rest.begin(), rest.end());
    return played;
}

// Ends the loop of "sound" at different places, also where the voice has read
// the start of the next pass, and compares each play with the decoded file.
inline void check_ending(const RangeContext& range, const PlayedLoop& loop,
                         std::size_t file_frames) {
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(file_frames);
    const std::size_t length = loop.end - loop.start;
    const std::vector<std::size_t> places{
        0,
        loop.start / 2,
        loop.start + (length / 2),
        loop.end - 4,
        loop.end - 3,
        loop.end - 2,
        loop.end - 1,
        loop.end,
        loop.end + 1,
        loop.end + (2 * length) - 2,
        loop.end + (2 * length) + 7,
    };
    for (const std::size_t ended : places) {
        const std::size_t frames = ended + length + file_frames;
        CHECK(max_difference(play_and_end(range, ended, frames),
                             played_to_end(whole, loop, ended, frames)) < range_tolerance);
    }
}

// The keys of a loop that ends at once, with a crossfade of `fade` seconds.
inline std::string now_settings(std::string_view mode, const PlayedLoop& loop,
                                std::string_view fade) {
    return loop_settings(mode, loop) + "\nloop_exit = 'now'\nloop_exit_fade = " + std::string(fade);
}

// The frames of a play from the start whose loop ends after `ended` frames and
// that crosses over to the ending in `fade` frames, then silence up to
// `frames` frames.
inline std::vector<float> crossed_to_end(const std::vector<float>& whole, const PlayedLoop& loop,
                                         std::size_t ended, std::size_t fade, std::size_t frames) {
    std::vector<float> samples = played_part(whole, 0, frames, loop);
    for (std::size_t frame = ended; frame < frames; ++frame) {
        const std::size_t index = frame - ended;
        const float share =
            std::min(static_cast<float>(index + 1) / static_cast<float>(fade + 1), 1.0F);
        for (std::size_t channel = 0; channel < 2; ++channel) {
            const std::size_t from = ((loop.end + index) * 2) + channel;
            float& sample = samples[(frame * 2) + channel];
            sample =
                (sample * (1.0F - share)) + ((from < whole.size() ? whole[from] : 0.0F) * share);
        }
    }
    return samples;
}

// Ends the loop of "sound" at once at different places.
inline void check_crossing(const RangeContext& range, const PlayedLoop& loop,
                           std::size_t file_frames, std::size_t fade) {
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(file_frames);
    const std::size_t length = loop.end - loop.start;
    const std::vector<std::size_t> places{
        0,
        loop.start / 2,
        loop.start + 7,
        // The crossfade goes over the end of the pass.
        loop.end - 100,
        loop.end - 2,
        loop.end,
        loop.end + length + 1,
    };
    for (const std::size_t ended : places) {
        const std::size_t frames = ended + file_frames - loop.end + 256;
        CHECK(max_difference(play_and_end(range, ended, frames),
                             crossed_to_end(whole, loop, ended, fade, frames)) < range_tolerance);
    }
}

} // namespace rakit::test
