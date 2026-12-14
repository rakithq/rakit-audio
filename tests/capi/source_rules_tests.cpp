// Tests of the play rules (voice steals, instance limits, fades, pitch and
// ended notifications) on voices that decode while they play: compressed
// Vorbis sounds and streams.
#include "golden_audio.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::max_difference;
using rakit::test::peak;
using rakit::test::TestHost;

namespace {

constexpr float tolerance = 1e-5F;

// The handles of the ended notifications.
struct Ended {
    std::vector<rkau_instance> instances;

    static void notify(void* user_data, const rkau_notification* notification) {
        auto& ended = *static_cast<Ended*>(user_data);
        if (notification->type == RKAU_NOTIFICATION_ENDED) {
            ended.instances.push_back(notification->instance);
        }
    }

    [[nodiscard]] std::size_t count(rkau_instance instance) const {
        std::size_t found = 0;
        for (const rkau_instance item : instances) {
            if (item == instance) {
                ++found;
            }
        }
        return found;
    }
};

// A context for an event file with the sweep (Vorbis) and a tone (WAV), with
// a notification recorder. The test sets the pools in `desc` before
// start().
class RulesHost {
  public:
    explicit RulesHost(std::string_view events) {
        const std::string sweep = rakit::test::golden_bytes("input_vorbis_sweep_mono.ogg");
        host.files.add("events.toml", std::string(events));
        host.files.add("sweep.ogg", sweep);
        host.streams.add("sweep.ogg", sweep);
        host.files.add("tone.wav", rakit::test::golden_bytes("input_tone_16bit_mono.wav"));
        desc = host.context_desc();
        desc.notifications =
            rkau_notification_callback{.user_data = &ended, .notify = &Ended::notify};
    }
    RulesHost(const RulesHost&) = delete;
    RulesHost& operator=(const RulesHost&) = delete;
    RulesHost(RulesHost&&) = delete;
    RulesHost& operator=(RulesHost&&) = delete;
    ~RulesHost() { rkau_context_destroy(context); }

    bool start() {
        return rkau_context_create(&desc, &context) == RKAU_OK &&
               rkau_event_file_load(context, "events.toml", 11) == RKAU_OK;
    }

    rkau_result play(std::string_view event, rkau_instance* out = nullptr) const {
        rkau_event_id event_id = 0;
        rkau_event_find(context, event.data(), event.size(), &event_id);
        return rkau_event_play(context, event_id, out);
    }

    void update() const { rkau_context_update(context, 1.0F / 60.0F); }

    std::vector<float> render(std::uint32_t frames) const {
        std::vector<float> samples(std::size_t{frames} * 2);
        rkau_context_render(context, samples.data(), frames);
        return samples;
    }

    [[nodiscard]] rkau_instance_state state(rkau_instance instance) const {
        rkau_instance_state out = 0;
        rkau_instance_get_state(context, instance, &out);
        return out;
    }

    TestHost host;
    Ended ended;
    rkau_context_desc desc{};
    rkau_context* context = nullptr;
};

// Plays `event` alone and renders `frames` frames, an update before each
// block of 1024 frames.
std::vector<float> play_alone(std::string_view events, std::string_view event,
                              std::uint32_t frames) {
    RulesHost rules(events);
    if (!rules.start() || rules.play(event) != RKAU_OK) {
        return {};
    }
    std::vector<float> all;
    for (std::uint32_t done = 0; done < frames; done += 1024) {
        rules.update();
        const std::vector<float> block = rules.render(1024);
        all.insert(all.end(), block.begin(), block.end());
    }
    return all;
}

} // namespace

TEST_CASE("pitch and fade in play the same on a decoded, compressed and streamed vorbis sound") {
    constexpr std::string_view settings = "pitch_semitones = 3.5\nfade_in = 0.05\n";
    const std::string events =
        "[events.d]\nsounds = ['sweep.ogg']\nload = 'decoded'\n" + std::string(settings) +
        "[events.c]\nsounds = ['sweep.ogg']\n" + std::string(settings) +
        "[events.s]\nsounds = ['sweep.ogg']\nload = 'stream'\n" + std::string(settings);
    const std::vector<float> decoded = play_alone(events, "d", 80000);
    const std::vector<float> compressed = play_alone(events, "c", 80000);
    const std::vector<float> streamed = play_alone(events, "s", 80000);
    REQUIRE(!decoded.empty());
    CHECK(peak(decoded) > 0.3F);
    CHECK(max_difference(compressed, decoded) <= tolerance);
    CHECK(max_difference(streamed, decoded) <= tolerance);
}

// The victim of a voice steal can still play on the voice until the start
// of the new instance: its decoder is free only after that start.
TEST_CASE("a voice steal from a compressed voice gives its decoder back after the new start") {
    RulesHost rules("[events.low]\nsounds = ['sweep.ogg']\npriority = 0\nloop = true\n"
                    "[events.mid]\nsounds = ['sweep.ogg']\npriority = 100\n"
                    "[events.high]\nsounds = ['tone.wav']\npriority = 200\n");
    rules.desc.max_voices = 2;
    rules.desc.max_decoders = 2;
    REQUIRE(rules.start());
    rkau_instance first = 0;
    rkau_instance second = 0;
    REQUIRE(rules.play("low", &first) == RKAU_OK);
    REQUIRE(rules.play("low", &second) == RKAU_OK);
    rules.update();
    rules.render(256);
    // The decoded tone takes the voice of the first low instance.
    REQUIRE(rules.play("high") == RKAU_OK);
    CHECK(rules.state(first) == RKAU_INSTANCE_STATE_ENDED);
    // Its decoder is not free yet, and the other one plays.
    CHECK(rules.play("mid") == RKAU_ERROR_POOL_FULL);
    rules.update();
    rules.render(256);
    rules.update();
    // The mixer started the tone: the decoder of the first low instance is
    // free, and the mid instance takes the voice of the second one.
    REQUIRE(rules.play("mid") == RKAU_OK);
    CHECK(rules.state(second) == RKAU_INSTANCE_STATE_ENDED);
    rules.update();
    CHECK(peak(rules.render(4800)) > 0.1F);
    rules.update();
    CHECK(rules.ended.count(first) == 1);
    CHECK(rules.ended.count(second) == 1);
}

TEST_CASE("a voice steal from a stream closes the stream after the new start") {
    RulesHost rules("[events.music]\nsounds = ['sweep.ogg']\nload = 'stream'\nloop = true\n"
                    "priority = 0\n"
                    "[events.high]\nsounds = ['tone.wav']\npriority = 200\n");
    rules.desc.max_voices = 1;
    rules.desc.max_streams = 1;
    REQUIRE(rules.start());
    rkau_instance music = 0;
    REQUIRE(rules.play("music", &music) == RKAU_OK);
    rules.update();
    CHECK(peak(rules.render(4800)) > 0.1F);
    REQUIRE(rules.play("high") == RKAU_OK);
    CHECK(rules.state(music) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(rules.host.streams.open_streams() == 1);
    // The stream is not free before the mixer starts the tone.
    CHECK(rules.play("music") == RKAU_ERROR_POOL_FULL);
    rules.update();
    rules.render(256);
    rules.update();
    CHECK(rules.host.streams.open_streams() == 0);
    CHECK(rules.ended.count(music) == 1);
    CHECK(rules.host.streams.errors() == 0);
}

TEST_CASE("an instance limit fades out the oldest stream and closes it after its fade") {
    RulesHost rules("[events.music]\nsounds = ['sweep.ogg']\nload = 'stream'\nloop = true\n"
                    "max_instances = 1\nat_limit = 'stop_oldest'\nfade_out = 0.1\n");
    rules.desc.max_streams = 2;
    REQUIRE(rules.start());
    rkau_instance first = 0;
    rkau_instance second = 0;
    REQUIRE(rules.play("music", &first) == RKAU_OK);
    rules.update();
    rules.render(4800);
    REQUIRE(rules.play("music", &second) == RKAU_OK);
    rules.update();
    CHECK(rules.state(first) == RKAU_INSTANCE_STATE_STOPPING);
    // 0.1 seconds of fade.
    rules.render(4800);
    rules.update();
    CHECK(rules.state(first) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(rules.state(second) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(rules.ended.count(first) == 1);
    CHECK(rules.host.streams.open_streams() == 1);
    CHECK(rkau_instance_stop(rules.context, second, 0.0F) == RKAU_OK);
    rules.update();
    rules.render(256);
    rules.update();
    CHECK(rules.host.streams.open_streams() == 0);
    CHECK(rules.ended.count(second) == 1);
}

TEST_CASE("a stream that plays to its end gives one ended notification and closes") {
    RulesHost rules("[events.music]\nsounds = ['sweep.ogg']\nload = 'stream'\n");
    REQUIRE(rules.start());
    rkau_instance music = 0;
    REQUIRE(rules.play("music", &music) == RKAU_OK);
    // 2 seconds of the file.
    for (int step = 0; step < 110; ++step) {
        rules.update();
        rules.render(1024);
    }
    rules.update();
    CHECK(rules.state(music) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(rules.ended.count(music) == 1);
    CHECK(rules.host.streams.open_streams() == 0);
}

TEST_CASE("decoders and streams come back after many steals and limit stops") {
    RulesHost rules("[events.c]\nsounds = ['sweep.ogg']\nloop = true\npriority = 10\n"
                    "max_instances = 2\nat_limit = 'stop_oldest'\nfade_out = 0.001\n"
                    "[events.s]\nsounds = ['sweep.ogg']\nload = 'stream'\nloop = true\n"
                    "priority = 20\nmax_instances = 2\nat_limit = 'stop_quietest'\n"
                    "[events.t]\nsounds = ['tone.wav']\npriority = 30\n"
                    "max_instances = 1\nat_limit = 'stop_oldest'\n");
    rules.desc.max_voices = 3;
    rules.desc.max_decoders = 6;
    rules.desc.max_streams = 3;
    rules.desc.stream_block_size = RKAU_MIN_STREAM_BLOCK_SIZE;
    REQUIRE(rules.start());
    std::vector<rkau_instance> handles;
    for (int step = 0; step < 300; ++step) {
        constexpr std::string_view events = "cst";
        const std::string_view event = events.substr(static_cast<std::size_t>(step % 3), 1);
        rkau_instance instance = 0;
        const rkau_result result = rules.play(event, &instance);
        CHECK((result == RKAU_OK || result == RKAU_ERROR_POOL_FULL));
        if (result == RKAU_OK) {
            handles.push_back(instance);
        }
        rules.update();
        rules.render(512);
    }
    // Each tone plays, and most streams and compressed sounds.
    CHECK(handles.size() > 180);
    // All stop: each decoder and stream comes back, and each instance gave
    // one ended notification.
    for (const rkau_instance instance : handles) {
        rkau_instance_stop(rules.context, instance, 0.0F);
    }
    for (int round = 0; round < 3; ++round) {
        rules.update();
        rules.render(512);
    }
    CHECK(rules.host.streams.open_streams() == 0);
    CHECK(rules.ended.instances.size() == handles.size());
    // Two decoders and the three streams are free again: two compressed
    // plays and three stream plays start, with a voice each.
    rules.desc.max_voices = 3;
    CHECK(rules.play("c") == RKAU_OK);
    CHECK(rules.play("s") == RKAU_OK);
    CHECK(rules.play("s") == RKAU_OK);
    CHECK(rules.host.streams.errors() == 0);
    CHECK(rules.host.allocator.errors() == 0);
}

// The victim of a steal ends at once, also when the new instance is a
// stream that waits for its first blocks.
TEST_CASE("a voice steal by a stream that waits for its first blocks silences the victim") {
    RulesHost rules("[events.low]\nsounds = ['sweep.ogg']\npriority = 0\nloop = true\n"
                    "[events.high]\nsounds = ['sweep.ogg']\nload = 'stream'\npriority = 200\n");
    rules.desc.max_voices = 1;
    rules.host.streams.set_mode(rakit::test::MemoryStreams::Mode::deferred);
    REQUIRE(rules.start());
    rkau_instance low = 0;
    REQUIRE(rules.play("low", &low) == RKAU_OK);
    rules.update();
    CHECK(peak(rules.render(4800)) > 0.1F);
    REQUIRE(rules.play("high") == RKAU_OK);
    CHECK(rules.state(low) == RKAU_INSTANCE_STATE_ENDED);
    for (int step = 0; step < 3; ++step) {
        rules.update();
        CHECK(peak(rules.render(4800)) == 0.0F);
    }
    CHECK(rules.ended.count(low) == 1);
    rules.host.streams.complete_reads();
    rules.update();
    CHECK(peak(rules.render(4800)) > 0.1F);
}
