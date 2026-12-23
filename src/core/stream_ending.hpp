// The start of the ending of a stream sound, in memory
// (docs/adr/0025-loop-ending.md): a voice that leaves its loop plays it while
// the ring gets the frames after it.
#pragma once

#include "core/loop_points.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

struct StreamReader;

// All plays of a sound with the same loop share one. The game thread
// fills it at the first play. After that it does not change, and the audio
// thread reads it.
struct StreamEnding {
    LoopKey loop;
    // Room for the frames. A crossfade does not use the last `rest_samples`:
    // they give the ring its time.
    std::span<float> samples;
    std::size_t rest_samples = 0;
    // The next ending of the sound.
    StreamEnding* next = nullptr;
    // An event or a section of music uses it. Work value of the event store.
    bool named = false;

    // The stream that fills it.
    const StreamReader* filler = nullptr;
    bool ready = false;
    // The frames that it has, from `first_frame` of the sound on.
    std::uint64_t first_frame = 0;
    std::uint32_t frames = 0;
    // The sound ends after them.
    bool whole = false;
    // The file that they came from. Another one needs a reload first.
    std::uint32_t channel_count = 0;
    std::uint32_t sample_rate = 0;
    std::uint64_t file_size = 0;
};

// The first ending of the list `first` for `loop`, or null.
[[nodiscard]] inline StreamEnding* find_ending(StreamEnding* first, const LoopKey& loop) noexcept {
    while (first != nullptr && first->loop != loop) {
        first = first->next;
    }
    return first;
}

} // namespace rakit::audio
