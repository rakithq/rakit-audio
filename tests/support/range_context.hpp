// The helpers of the tests of start positions and loop points: a context with
// one event for a sound file, and what a play of a part of the file must give.
#pragma once

#include "golden_audio.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace rakit::test {

// The fade in of a sound that starts in the middle: 5 ms at 48 kHz.
constexpr std::size_t start_fade_frames = 240;

// A context in stereo, at 48 kHz or at the rate of the test, with the events "sound", which plays
// one sound file with the settings of the test, and "whole", which plays the same file decoded,
// from its start and with no loop.
class RangeContext {
  public:
    // `name` is the name of the sound file, and `settings` has lines of the
    // event "sound". `prepare(desc)` can change the description of the context
    // and `opened(context)` can use it before the event file loads.
    template <class Prepare, class Opened>
    RangeContext(const std::string& name, const std::string& bytes, std::string_view settings,
                 const Prepare& prepare, const Opened& opened)
        : context(create(host, rate, prepare)), load_result(load(name, bytes, settings, opened)) {}
    RangeContext(const std::string& name, const std::string& bytes, std::string_view settings)
        : RangeContext(name, bytes, settings, [](rkau_context_desc&) {}, [](rkau_context*) {}) {}
    ~RangeContext() {
        // A pending read keeps the context: complete it, then destroy.
        host.streams.set_mode(MemoryStreams::Mode::synchronous);
        host.streams.hold(false);
        while (host.streams.pending_reads() > 0) {
            host.streams.complete_reads();
        }
        rkau_context_destroy(context);
    }
    RangeContext(const RangeContext&) = delete;
    RangeContext& operator=(const RangeContext&) = delete;
    RangeContext(RangeContext&&) = delete;
    RangeContext& operator=(RangeContext&&) = delete;

    [[nodiscard]] bool ok() const noexcept { return context != nullptr && load_result == RKAU_OK; }

    [[nodiscard]] rkau_event_id event(std::string_view name = "sound") const {
        rkau_event_id event_id = 0;
        rkau_event_find(context, name.data(), name.size(), &event_id);
        return event_id;
    }

    // Plays "sound" from `seconds`, and gives a stream the updates that its
    // first reads need.
    rkau_instance play_at(double seconds) const {
        rkau_instance instance = 0;
        CHECK(rkau_event_play_at(context, event(), seconds, &instance) == RKAU_OK);
        settle();
        return instance;
    }

    void settle() const {
        constexpr int updates = 64;
        for (int count = 0; count < updates; ++count) {
            update();
        }
    }

    // The time of the frame `frame`.
    [[nodiscard]] double seconds(std::size_t frame) const {
        return static_cast<double>(frame) / rate;
    }

    // The fade in of a sound that starts in the middle.
    [[nodiscard]] std::size_t fade_frames() const {
        return static_cast<std::size_t>(std::lround(rate / 200.0));
    }

    // One update, after the reads of the last one are done.
    void update() const {
        if (host.streams.pending_reads() > 0) {
            host.streams.complete_reads();
        }
        rkau_context_update(context, 0.0F);
    }

    // Renders `frames` stereo frames, with an update after each block.
    [[nodiscard]] std::vector<float> render(std::size_t frames) const {
        constexpr std::size_t block = 256;
        std::vector<float> samples(frames * 2, 99.0F);
        for (std::size_t first = 0; first < frames; first += block) {
            rkau_context_render(context, samples.data() + (first * 2),
                                static_cast<std::uint32_t>(std::min(block, frames - first)));
            update();
        }
        return samples;
    }

    // The first `frames` frames of the file, from the event "whole".
    [[nodiscard]] std::vector<float> whole(std::size_t frames) const {
        rkau_instance instance = 0;
        CHECK(rkau_event_play(context, event("whole"), &instance) == RKAU_OK);
        rkau_context_update(context, 0.0F);
        std::vector<float> samples = render(frames);
        // It ended already when `frames` are the whole file.
        static_cast<void>(rkau_instance_stop(context, instance, 0.0F));
        rkau_context_update(context, 0.0F);
        static_cast<void>(render(1));
        return samples;
    }

    [[nodiscard]] rkau_instance_state state(rkau_instance instance) const {
        rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
        CHECK(rkau_instance_get_state(context, instance, &state) == RKAU_OK);
        return state;
    }

    [[nodiscard]] double position(rkau_instance instance) const {
        double seconds = -1.0;
        CHECK(rkau_instance_get_play_position(context, instance, &seconds) == RKAU_OK);
        return seconds;
    }

    // The host completes the reads of the context, which are no part of what a
    // test sees.
    mutable TestHost host;
    double rate = 0.0;
    rkau_context* context = nullptr;
    rkau_result load_result = RKAU_ERROR_INVALID_ARGUMENT;

  private:
    static rkau_context* create(TestHost& host, double& rate,
                                const std::function<void(rkau_context_desc&)>& prepare) {
        rkau_context* made = nullptr;
        rkau_context_desc desc = host.context_desc();
        prepare(desc);
        rate = desc.sample_rate;
        rkau_context_create(&desc, &made);
        return made;
    }
    template <class Opened>
    [[nodiscard]] rkau_result load(const std::string& name, const std::string& bytes,
                                   std::string_view settings, const Opened& opened) const {
        host.files.add("events.toml", "[events.sound]\nsounds = ['" + name + "']\n" +
                                          std::string(settings) + "\n[events.whole]\nsounds = ['" +
                                          name + "']\nload = 'decoded'\n");
        host.files.add(name, bytes);
        host.streams.add(name, bytes);
        opened(context);
        return rkau_event_file_load(context, "events.toml", 11);
    }
};

// The part of a file that a play repeats: the frames from `start` to before
// `end`.
struct PlayedLoop {
    std::size_t start = 0;
    std::size_t end = 0;
};

// The largest difference of two plays of the same frames.
constexpr float range_tolerance = 1e-6F;

// What a play from frame `first` gives in `frames` stereo frames, when
// `whole` has the frames of the file: with a loop when its end is not 0, with
// silence after the end of the file, and with the fade in of a start in the
// middle.
inline std::vector<float> played_part(const std::vector<float>& whole, std::size_t first,
                                      std::size_t frames, const PlayedLoop& loop,
                                      std::size_t fade_frames) {
    std::vector<float> samples;
    samples.reserve(frames * 2);
    std::size_t frame = first;
    for (std::size_t count = 0; count < frames; ++count) {
        const float fade = first > 0 && count < fade_frames
                               ? static_cast<float>(count + 1) / static_cast<float>(fade_frames)
                               : 1.0F;
        const bool inside = (frame * 2) + 1 < whole.size();
        samples.push_back(inside ? whole[frame * 2] * fade : 0.0F);
        samples.push_back(inside ? whole[(frame * 2) + 1] * fade : 0.0F);
        ++frame;
        if (loop.end > 0 && frame == loop.end) {
            frame = loop.start;
        }
    }
    return samples;
}
// The same with the fade in at 48 kHz.
inline std::vector<float> played_part(const std::vector<float>& whole, std::size_t first,
                                      std::size_t frames, const PlayedLoop& loop = {}) {
    return played_part(whole, first, frames, loop, start_fade_frames);
}

// The settings of a loop between two frames.
inline std::string loop_settings(std::string_view mode, const PlayedLoop& loop) {
    return "loop = true\nload = '" + std::string(mode) +
           "'\nloop_start = " + std::to_string(loop.start) +
           "\nloop_end = " + std::to_string(loop.end);
}

// Plays the event "sound" of `range` from each of `starts` to its end.
inline void check_starts(const RangeContext& range, const std::vector<std::size_t>& starts,
                         std::size_t file_frames) {
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(file_frames);
    for (const std::size_t start : starts) {
        const rkau_instance instance = range.play_at(range.seconds(start));
        const std::size_t frames = file_frames - start + 512;
        CHECK(max_difference(range.render(frames),
                             played_part(whole, start, frames, {}, range.fade_frames())) <
              range_tolerance);
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    }
}

// Plays `range` from its start, from the middle of its intro and from the
// middle of its loop, and compares each play with the parts of the decoded
// file. A start after the loop plays the ending of the sound once. A loop up to
// the end of the sound has no ending: the play is where the loop is then.
inline void check_loop(const RangeContext& range, const PlayedLoop& loop, std::size_t file_frames) {
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(file_frames);
    const std::size_t length = loop.end - loop.start;
    const std::size_t frames = loop.end + (3 * length) + 100;
    std::vector<std::size_t> starts{
        0, loop.start / 2, loop.start, std::min(loop.start + 1, loop.end - 1), loop.end - 1,
    };
    if (loop.end == file_frames) {
        starts.insert(starts.end(), {loop.end, loop.end + (5 * length) + 7});
    }
    for (const std::size_t start : starts) {
        const std::size_t first =
            start < loop.end ? start : loop.start + ((start - loop.start) % length);
        const rkau_instance instance = range.play_at(range.seconds(start));
        CHECK(max_difference(range.render(frames),
                             played_part(whole, first, frames, loop, range.fade_frames())) <
              range_tolerance);
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
        CHECK(rkau_instance_stop(range.context, instance, 0.0F) == RKAU_OK);
        rkau_context_update(range.context, 0.0F);
        static_cast<void>(range.render(1));
    }
    if (loop.end < file_frames) {
        check_starts(range, {loop.end, (loop.end + file_frames) / 2, file_frames - 1}, file_frames);
        const rkau_instance late = range.play_at(range.seconds(file_frames));
        CHECK(range.state(late) == RKAU_INSTANCE_STATE_ENDED);
    }
}

// Small blocks, so that a short file has many of them.
inline void small_blocks(rkau_context_desc& desc) {
    desc.stream_block_size = 4096;
    desc.stream_blocks_ahead = 2;
}

inline void no_change(rkau_context* /*context*/) {}

// Plays a loop of `bytes` at a pitch between two frames, and compares the
// modes that decode while they play with the decoded one, over three jumps.
template <class Opened>
void check_pitched_loop(const std::string& name, const std::string& bytes, const Opened& opened) {
    constexpr std::size_t frames = 60000;
    const auto play = [&](std::string_view mode) {
        const RangeContext range(
            name, bytes,
            "load = '" + std::string(mode) +
                "'\nloop = true\nloop_start = 12000\nloop_end = 30001\npitch_semitones = 7",
            [](rkau_context_desc&) {}, opened);
        CHECK(range.ok());
        range.play_at(0.0);
        return range.render(frames);
    };
    const std::vector<float> decoded = play("decoded");
    CHECK(max_difference(play("compressed"), decoded) < range_tolerance);
    CHECK(max_difference(play("stream"), decoded) < range_tolerance);
}

} // namespace rakit::test
