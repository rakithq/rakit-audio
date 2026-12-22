// The helpers of the tests of the music through the C API: the text of pieces
// of music, and a context that plays them.
#pragma once

#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rakit::test {

// One section of half a second at 48000 frames per second: 24000 frames.
inline std::string section(std::string_view piece, std::string_view name, std::string_view layers) {
    return "[music." + std::string(piece) + ".sections." + std::string(name) +
           "]\nbars = 1\nlayers = [" + std::string(layers) + "]\n";
}
constexpr std::size_t section_length = 24000;

inline std::string piece(std::string_view name, std::string_view keys = "load = 'decoded'\n") {
    return "[music." + std::string(name) + "]\nbpm = 120\nbeats_per_bar = 1\n" + std::string(keys);
}

constexpr std::string_view one_layer = "{ sound = 'tone.wav' }";

// The key for the load mode `mode` of a piece.
inline std::string load_key(std::string_view mode) {
    return "load = '" + std::string(mode) + "'\n";
}

constexpr std::array<std::string_view, 3> load_modes{"decoded", "compressed", "stream"};

// The piece "fight" in the load mode `mode`, for sections of fight_section():
// 2 bars with 2 beats each.
constexpr std::size_t fight_beat = 12000;
constexpr std::size_t fight_bar = 2 * fight_beat;
constexpr std::size_t fight_length = 2 * fight_bar;
inline std::string fight(std::string_view mode, std::string_view keys = {}) {
    return "[music.fight]\nbpm = 240\nbeats_per_bar = 2\n" + load_key(mode) + std::string(keys);
}
// Its section `name` with the sound file `file` and the keys `keys`.
inline std::string fight_section(std::string_view name, std::string_view file,
                                 std::string_view keys = {}) {
    return "[music.fight.sections." + std::string(name) + "]\nbars = 2\nlayers = [{ sound = '" +
           std::string(file) + "' }]\n" + std::string(keys) + "\n";
}

// The frames of ramp_wav() from `first` on.
inline std::vector<float> ramp_from(std::size_t first, std::size_t frames) {
    std::vector<float> samples(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        samples[frame] = ramp_at(first + frame);
    }
    return samples;
}

// True when all of `samples` are `value`.
inline bool all_are(const std::vector<float>& samples, float value) {
    return std::ranges::all_of(samples, [&](float sample) { return sample == value; });
}

inline rkau_music_id find_music(rkau_context* context, std::string_view name) {
    rkau_music_id music = 99;
    const rkau_result result = rkau_music_find(context, name.data(), name.size(), &music);
    CHECK((result == RKAU_OK) == (music != 0));
    return music;
}

inline rkau_music_section_id find_section(rkau_context* context, rkau_music_id music,
                                          std::string_view name) {
    rkau_music_section_id section = 99;
    const rkau_result result =
        rkau_music_find_section(context, music, name.data(), name.size(), &section);
    CHECK((result == RKAU_OK) == (section != 0));
    return section;
}

// A context at 48 kHz in stereo whose files are for all load modes.
class MusicContext {
  public:
    explicit MusicContext(const std::function<void(rkau_context_desc&)>& prepare =
                              [](rkau_context_desc&) {}) {
        rkau_context_desc desc = host.context_desc();
        prepare(desc);
        CHECK(rkau_context_create(&desc, &context) == RKAU_OK);
    }
    ~MusicContext() {
        // A pending read keeps the context: complete it, then destroy.
        while (host.streams.pending_reads() > 0) {
            host.streams.complete_reads();
        }
        CHECK(rkau_context_destroy(context) == RKAU_OK);
        CHECK(host.streams.errors() == 0);
        CHECK(host.allocator.errors() == 0);
    }
    MusicContext(const MusicContext&) = delete;
    MusicContext& operator=(const MusicContext&) = delete;
    MusicContext(MusicContext&&) = delete;
    MusicContext& operator=(MusicContext&&) = delete;

    [[nodiscard]] rkau_context* get() const noexcept { return context; }

    void add(const std::string& name, const std::string& bytes) {
        host.files.add(name, bytes);
        host.streams.add(name, bytes);
    }
    // Puts `bytes` in the file `name` and tells the context.
    rkau_result change(const std::string& name, const std::string& bytes) {
        add(name, bytes);
        return rkau_file_changed(context, name.data(), name.size());
    }
    rkau_result load(std::string_view toml, const std::string& path = "events.toml") {
        host.files.add(path, std::string(toml));
        return rkau_event_file_load(context, path.data(), path.size());
    }
    rkau_result load_mix(std::string_view toml) {
        host.files.add("mix.toml", std::string(toml));
        return rkau_mix_load(context, "mix.toml", 8);
    }

    // Loads an event file, and plays the start section of its piece "fight".
    void start(std::string_view toml) {
        CHECK(load(toml) == RKAU_OK);
        CHECK(play() == RKAU_OK);
        settle();
    }
    // Plays the section `name` of the piece "fight", or its start section.
    [[nodiscard]] rkau_result play(std::string_view name = {}) const {
        const rkau_music_id fight = find_music(context, "fight");
        return rkau_music_play(context, fight,
                               name.empty() ? 0 : find_section(context, fight, name));
    }
    [[nodiscard]] rkau_instance play_event(std::string_view name) const {
        rkau_event_id event = 0;
        rkau_instance instance = 0;
        CHECK(rkau_event_find(context, name.data(), name.size(), &event) == RKAU_OK);
        CHECK(rkau_event_play(context, event, &instance) == RKAU_OK);
        return instance;
    }

    // One update, after the reads of the last one are done.
    void update(float seconds = 0.0F) {
        host.streams.complete_reads();
        rkau_context_update(context, seconds);
    }
    // The updates that the first reads of the streams need.
    void settle() {
        constexpr int updates = 64;
        for (int count = 0; count < updates; ++count) {
            update();
        }
    }
    // One update and 10 ms of the left channel, with no complete reads.
    [[nodiscard]] std::vector<float> late_frame() const {
        CHECK(rkau_context_update(context, 0.01F) == RKAU_OK);
        std::vector<float> left(game_frame);
        render_block(left);
        return left;
    }
    // Renders the left channel of `frames` frames, with an update after each
    // game frame of 10 ms.
    [[nodiscard]] std::vector<float> render(std::size_t frames) {
        std::vector<float> left(frames);
        for (std::size_t first = 0; first < frames; first += game_frame) {
            render_block(std::span(left).subspan(first, std::min(game_frame, frames - first)));
            update(0.01F);
        }
        return left;
    }

    TestHost host;
    rkau_context* context = nullptr;

  private:
    static constexpr std::size_t game_frame = 480;

    // Renders at most one game frame, and gives its left channel.
    void render_block(std::span<float> left) const {
        std::vector<float> block(left.size() * 2);
        CHECK(rkau_context_render(context, block.data(), static_cast<std::uint32_t>(left.size())) ==
              RKAU_OK);
        for (std::size_t frame = 0; frame < left.size(); ++frame) {
            left[frame] = block[frame * 2];
        }
    }
};

// The rows of the live instances.
inline std::vector<rkau_debug_voice> debug_voices(const MusicContext& context) {
    std::vector<rkau_debug_voice> voices(32);
    voices[0].struct_size = sizeof(rkau_debug_voice);
    std::uint32_t count = 0;
    CHECK(rkau_debug_get_voices(context.get(), voices.data(), 32, &count) == RKAU_OK);
    voices.resize(count);
    return voices;
}

// The left channel of the frames of a file, looped with passes of `length`
// frames: silence follows its last frame.
inline std::vector<float> looped_file(const std::vector<float>& file, std::size_t frames,
                                      std::size_t length) {
    std::vector<float> samples(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        const std::size_t index = frame % length;
        samples[frame] = index < file.size() ? file[index] : 0.0F;
    }
    return samples;
}

} // namespace rakit::test
