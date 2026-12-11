// Tests of instance states and "ended" notifications through the C API.
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::TestHost;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

// A float WAV file of `frames` frames of 0.5.
std::string half_wav(std::size_t frames) {
    return rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32},
                                 std::vector<double>(frames, 0.5));
}

// One notification as the callback got it.
struct Received {
    std::uint32_t struct_size = 0;
    rkau_notification_type type = 0;
    rkau_instance instance = 0;
    rkau_event_id event = 0;
};

// Records notifications. A test can set `on_notify` to call the C API from
// inside the callback.
struct Recorder {
    std::vector<Received> received;
    rkau_context* context = nullptr;
    void (*on_notify)(Recorder& recorder, const rkau_notification& notification) = nullptr;
    std::vector<rkau_result> results;
    rkau_instance target = 0;

    static void notify(void* user_data, const rkau_notification* notification) {
        auto& recorder = *static_cast<Recorder*>(user_data);
        recorder.received.push_back(Received{
            .struct_size = notification->struct_size,
            .type = notification->type,
            .instance = notification->instance,
            .event = notification->event,
        });
        if (recorder.on_notify != nullptr) {
            recorder.on_notify(recorder, *notification);
        }
    }
};

// A context with a notification recorder, pool sizes, and the events
// "short" (480 frames), "long" (48000 frames) and "silent" (no sound).
class NotifyingContext {
  public:
    explicit NotifyingContext(TestHost& host, std::uint32_t max_voices = 0,
                              std::uint32_t max_instances = 0) {
        host.files.add("short.wav", half_wav(480));
        host.files.add("long.wav", half_wav(48000));
        host.files.add("events.toml", "[events.short]\nsounds = ['short.wav']\n"
                                      "[events.long]\nsounds = ['long.wav']\nfade_out = 0.01\n"
                                      "[events.silent]\nsounds = []\n");
        rkau_context_desc desc = host.context_desc();
        desc.max_voices = max_voices;
        desc.max_instances = max_instances;
        desc.notifications = rkau_notification_callback{
            .user_data = &recorder_,
            .notify = &Recorder::notify,
        };
        result_ = rkau_context_create(&desc, &context_);
        recorder_.context = context_;
        if (result_ == RKAU_OK) {
            result_ = rkau_event_file_load(context_, "events.toml", 11);
        }
    }
    ~NotifyingContext() { rkau_context_destroy(context_); }
    NotifyingContext(const NotifyingContext&) = delete;
    NotifyingContext& operator=(const NotifyingContext&) = delete;
    NotifyingContext(NotifyingContext&&) = delete;
    NotifyingContext& operator=(NotifyingContext&&) = delete;

    [[nodiscard]] bool ok() const noexcept { return result_ == RKAU_OK; }
    [[nodiscard]] rkau_context* get() const noexcept { return context_; }

    [[nodiscard]] rkau_event_id event(std::string_view name) const {
        rkau_event_id found = 0;
        rkau_event_find(context_, name.data(), name.size(), &found);
        return found;
    }

    [[nodiscard]] rkau_instance play(std::string_view name) const {
        rkau_instance instance = 0;
        rkau_event_play(context_, event(name), &instance);
        return instance;
    }

    // Plays `name` with no handle (fire and forget).
    void fire(std::string_view name) const { rkau_event_play(context_, event(name), nullptr); }

    [[nodiscard]] rkau_instance_state state(rkau_instance instance) const {
        rkau_instance_state state = 99;
        if (rkau_instance_get_state(context_, instance, &state) != RKAU_OK) {
            return 98;
        }
        return state;
    }

    void update() const { rkau_context_update(context_, 0.0F); }

    void render(std::uint32_t frames) const {
        std::vector<float> samples(std::size_t{frames} * 2);
        rkau_context_render(context_, samples.data(), frames);
    }

    Recorder& recorder() noexcept { return recorder_; }

  private:
    Recorder recorder_;
    rkau_context* context_ = nullptr;
    rkau_result result_ = RKAU_ERROR_INVALID_ARGUMENT;
};

} // namespace

TEST_CASE("instance get_state gives PLAYING after play, then ENDED after the sound ends") {
    TestHost host;
    const NotifyingContext context(host);
    REQUIRE(context.ok());
    const rkau_instance instance = context.play("short");
    REQUIRE(instance != 0);
    CHECK(context.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    context.update();
    context.render(240);
    context.update();
    CHECK(context.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    context.render(240);
    // The sound finished in the render; the state changes at the update.
    CHECK(context.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    context.update();
    CHECK(context.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("instance get_state gives STOPPING during the fade of a stop") {
    TestHost host;
    const NotifyingContext context(host);
    REQUIRE(context.ok());
    const rkau_instance instance = context.play("long");
    context.update();
    context.render(256);
    REQUIRE(rkau_instance_stop(context.get(), instance, RKAU_FADE_EVENT) == RKAU_OK);
    CHECK(context.state(instance) == RKAU_INSTANCE_STATE_STOPPING);
    context.update();
    context.render(256);
    context.update();
    CHECK(context.state(instance) == RKAU_INSTANCE_STATE_STOPPING);
    // The fade of 480 frames ends in the next render.
    context.render(256);
    context.update();
    CHECK(context.state(instance) == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("instance get_state gives ENDED for the handle of an ended instance in a reused slot") {
    TestHost host;
    const NotifyingContext context(host, 0, 1);
    REQUIRE(context.ok());
    const rkau_instance first = context.play("silent");
    context.update();
    const rkau_instance second = context.play("long");
    REQUIRE(second != 0);
    REQUIRE(second != first);
    CHECK(context.state(first) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.state(second) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(rkau_instance_stop(context.get(), first, 0.0F) == RKAU_ERROR_STALE_HANDLE);
}

TEST_CASE("instance get_state rejects a handle that was never given and null arguments") {
    TestHost host;
    const NotifyingContext context(host, 0, 4);
    REQUIRE(context.ok());
    const rkau_instance instance = context.play("long");
    rkau_instance_state state = 77;
    CHECK(rkau_instance_get_state(context.get(), 0, &state) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
    state = 77;
    CHECK(rkau_instance_get_state(context.get(), (std::uint64_t{1} << 32U) | 4U, &state) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
    // The index of the handle with generation 0.
    CHECK(rkau_instance_get_state(context.get(), instance & 0xFFFFFFFFU, &state) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    state = 77;
    CHECK(rkau_instance_get_state(nullptr, instance, &state) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
    CHECK(rkau_instance_get_state(context.get(), instance, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(context.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("an ended notification comes once, in the update after the sound ends") {
    TestHost host;
    NotifyingContext context(host);
    REQUIRE(context.ok());
    const rkau_instance instance = context.play("short");
    context.update();
    CHECK(context.recorder().received.empty());
    context.render(480);
    CHECK(context.recorder().received.empty());
    context.update();
    REQUIRE(context.recorder().received.size() == 1);
    const Received& got = context.recorder().received[0];
    CHECK(got.struct_size == sizeof(rkau_notification));
    CHECK(got.type == RKAU_NOTIFICATION_ENDED);
    CHECK(got.instance == instance);
    CHECK(got.event == context.event("short"));
    context.render(480);
    context.update();
    context.update();
    CHECK(context.recorder().received.size() == 1);
}

TEST_CASE("an ended notification comes for a stopped, a never started and a silent instance") {
    TestHost host;
    NotifyingContext context(host);
    REQUIRE(context.ok());
    const rkau_instance stopped = context.play("long");
    context.update();
    context.render(256);
    REQUIRE(rkau_instance_stop(context.get(), stopped, 0.0F) == RKAU_OK);
    const rkau_instance never = context.play("long");
    REQUIRE(rkau_instance_stop(context.get(), never, 0.0F) == RKAU_OK);
    const rkau_instance silent = context.play("silent");
    context.update();
    // The never started and the silent instance end at this update.
    REQUIRE(context.recorder().received.size() == 2);
    std::vector<rkau_instance> ended = {
        context.recorder().received[0].instance,
        context.recorder().received[1].instance,
    };
    std::ranges::sort(ended);
    std::vector<rkau_instance> expected = {never, silent};
    std::ranges::sort(expected);
    CHECK(ended == expected);
    CHECK(context.state(never) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.state(silent) == RKAU_INSTANCE_STATE_ENDED);
    context.render(256);
    context.update();
    REQUIRE(context.recorder().received.size() == 3);
    CHECK(context.recorder().received[2].instance == stopped);
    CHECK(context.recorder().received[2].event == context.event("long"));
}

TEST_CASE("ended notifications come for many instances that end in one block, none lost") {
    TestHost host;
    NotifyingContext context(host, 256, 256);
    REQUIRE(context.ok());
    std::vector<rkau_instance> played;
    played.reserve(256);
    for (int index = 0; index < 256; ++index) {
        played.push_back(context.play("short"));
    }
    REQUIRE(std::ranges::find(played, rkau_instance{0}) == played.end());
    context.update();
    context.render(480);
    CHECK(context.recorder().received.empty());
    context.update();
    REQUIRE(context.recorder().received.size() == 256);
    std::vector<rkau_instance> ended;
    ended.reserve(context.recorder().received.size());
    for (const Received& got : context.recorder().received) {
        ended.push_back(got.instance);
    }
    std::ranges::sort(ended);
    std::ranges::sort(played);
    CHECK(ended == played);
    for (const rkau_instance instance : played) {
        CHECK(context.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    }
}

TEST_CASE("the notification callback can play, stop and get states, but not update or load") {
    TestHost host;
    NotifyingContext context(host);
    REQUIRE(context.ok());
    const rkau_instance other = context.play("long");
    context.recorder().target = other;
    context.recorder().on_notify = [](Recorder& recorder, const rkau_notification& notification) {
        if (!recorder.results.empty()) {
            return;
        }
        rkau_instance_state state = 99;
        recorder.results.push_back(
            rkau_instance_get_state(recorder.context, notification.instance, &state));
        recorder.results.push_back(static_cast<rkau_result>(state));
        rkau_instance played = 0;
        recorder.results.push_back(rkau_event_play(recorder.context, notification.event, &played));
        recorder.results.push_back(rkau_instance_get_state(recorder.context, played, &state));
        recorder.results.push_back(static_cast<rkau_result>(state));
        recorder.results.push_back(
            rkau_instance_stop(recorder.context, recorder.target, RKAU_FADE_EVENT));
        recorder.results.push_back(rkau_context_update(recorder.context, 0.0F));
        recorder.results.push_back(rkau_event_file_load(recorder.context, "x.toml", 6));
        recorder.results.push_back(rkau_context_destroy(recorder.context));
    };
    context.fire("silent");
    context.update();
    REQUIRE(context.recorder().received.size() == 1);
    CHECK(
        (context.recorder().results ==
         std::vector<rkau_result>{RKAU_OK, RKAU_INSTANCE_STATE_ENDED, RKAU_OK, RKAU_OK,
                                  RKAU_INSTANCE_STATE_PLAYING, RKAU_OK, RKAU_ERROR_INVALID_ARGUMENT,
                                  RKAU_ERROR_INVALID_ARGUMENT, RKAU_ERROR_INVALID_ARGUMENT}));
    CHECK(context.state(other) == RKAU_INSTANCE_STATE_STOPPING);
    // The play from the callback is a new silent instance: it ends at the
    // next update.
    context.recorder().on_notify = nullptr;
    context.update();
    REQUIRE(context.recorder().received.size() == 2);
    CHECK(context.recorder().received[1].event == context.event("silent"));
    // After the callback, update works again.
    CHECK(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
}

TEST_CASE("update allocates no memory while instances end and notify") {
    TestHost host;
    NotifyingContext context(host);
    REQUIRE(context.ok());
    for (int index = 0; index < 20; ++index) {
        context.fire(index % 2 == 0 ? "short" : "silent");
    }
    context.update();
    context.recorder().received.reserve(64);
    const std::size_t before = host.allocator.total_allocations();
    context.render(480);
    context.update();
    CHECK(context.recorder().received.size() == 20);
    CHECK(host.allocator.total_allocations() == before);
}

namespace {

// A context with a notification recorder and the events of `toml`, which
// play the files "half.wav" (0.5 for 1 second) and "quarter.wav" (0.25 for
// 1 second).
class LimitContext {
  public:
    LimitContext(TestHost& host, std::string_view toml, std::uint32_t max_voices = 0) {
        host.files.add("half.wav", half_wav(48000));
        host.files.add("quarter.wav",
                       rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32},
                                             std::vector<double>(48000, 0.25)));
        host.files.add("events.toml", std::string(toml));
        rkau_context_desc desc = host.context_desc();
        desc.max_voices = max_voices;
        desc.notifications = rkau_notification_callback{
            .user_data = &recorder_,
            .notify = &Recorder::notify,
        };
        result_ = rkau_context_create(&desc, &context_);
        if (result_ == RKAU_OK) {
            result_ = rkau_event_file_load(context_, "events.toml", 11);
        }
    }
    ~LimitContext() { rkau_context_destroy(context_); }
    LimitContext(const LimitContext&) = delete;
    LimitContext& operator=(const LimitContext&) = delete;
    LimitContext(LimitContext&&) = delete;
    LimitContext& operator=(LimitContext&&) = delete;

    [[nodiscard]] bool ok() const noexcept { return result_ == RKAU_OK; }
    [[nodiscard]] rkau_context* get() const noexcept { return context_; }

    [[nodiscard]] rkau_event_id event(std::string_view name) const {
        rkau_event_id found = 0;
        rkau_event_find(context_, name.data(), name.size(), &found);
        return found;
    }

    // Plays `name` and gives the handle, or 0 with the result in last().
    rkau_instance play(std::string_view name) {
        rkau_instance instance = 99;
        last_ = rkau_event_play(context_, event(name), &instance);
        return instance;
    }

    [[nodiscard]] rkau_instance_state state(rkau_instance instance) const {
        rkau_instance_state state = 99;
        rkau_instance_get_state(context_, instance, &state);
        return state;
    }

    void update(float seconds = 0.0F) const { rkau_context_update(context_, seconds); }

    // The left channel of the next `frames` frames.
    [[nodiscard]] std::vector<float> render(std::uint32_t frames) const {
        std::vector<float> samples(std::size_t{frames} * 2);
        rkau_context_render(context_, samples.data(), frames);
        std::vector<float> left;
        left.reserve(frames);
        for (std::size_t frame = 0; frame < frames; ++frame) {
            left.push_back(samples[frame * 2]);
        }
        return left;
    }

    Recorder& recorder() noexcept { return recorder_; }
    [[nodiscard]] rkau_result last() const noexcept { return last_; }

  private:
    Recorder recorder_;
    rkau_result last_ = RKAU_OK;
    rkau_context* context_ = nullptr;
    rkau_result result_ = RKAU_ERROR_INVALID_ARGUMENT;
};

} // namespace

namespace {

// Plays "high" in `context` and tells which of two instances its voice steal
// ended: the name of the one that ended while the other still plays,
// "failed" for a play or a setup that failed, and "none" otherwise.
std::string steal_victim(LimitContext& context, rkau_instance first, const char* first_name,
                         rkau_instance second, const char* second_name) {
    if (!context.ok() || first == 0 || second == 0) {
        return "failed";
    }
    context.play("high");
    if (context.last() != RKAU_OK) {
        return "failed";
    }
    const bool first_ended = context.state(first) == RKAU_INSTANCE_STATE_ENDED;
    const bool second_ended = context.state(second) == RKAU_INSTANCE_STATE_ENDED;
    if (first_ended != second_ended) {
        return first_ended ? first_name : second_name;
    }
    return "none";
}

} // namespace

TEST_CASE("instance limit skip gives INSTANCE_LIMIT and does not count stopping instances") {
    TestHost host;
    LimitContext context(host, "[events.step]\nsounds = ['half.wav']\nmax_instances = 2\n"
                               "fade_out = 0.1\n"
                               "[events.other]\nsounds = ['half.wav']\n");
    REQUIRE(context.ok());
    const rkau_instance first = context.play("step");
    const rkau_instance second = context.play("step");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.play("step") == 0);
    CHECK(context.last() == RKAU_ERROR_INSTANCE_LIMIT);
    // Another event has its own limit.
    context.play("other");
    CHECK(context.last() == RKAU_OK);
    context.update();
    CHECK(context.render(10)[5] == 1.5F);
    REQUIRE(rkau_instance_stop(context.get(), first, RKAU_FADE_EVENT) == RKAU_OK);
    CHECK(context.play("step") != 0);
    CHECK(context.last() == RKAU_OK);
    CHECK(context.state(first) == RKAU_INSTANCE_STATE_STOPPING);
    CHECK(context.state(second) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(context.play("step") == 0);
    CHECK(context.last() == RKAU_ERROR_INSTANCE_LIMIT);
}

TEST_CASE("instance limit stop_oldest fades out the oldest instance of the event") {
    TestHost host;
    LimitContext context(host, "[events.step]\nsounds = ['half.wav']\nmax_instances = 2\n"
                               "at_limit = 'stop_oldest'\nfade_out = 0.005\n");
    REQUIRE(context.ok());
    const rkau_instance first = context.play("step");
    const rkau_instance second = context.play("step");
    context.update();
    CHECK(context.render(10)[5] == 1.0F);
    const rkau_instance third = context.play("step");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(first) == RKAU_INSTANCE_STATE_STOPPING);
    CHECK(context.state(second) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(context.state(third) == RKAU_INSTANCE_STATE_PLAYING);
    context.update();
    // The oldest fades out over 240 frames while the new one starts.
    const std::vector<float> left = context.render(480);
    CHECK(std::fabs(left[0] - (1.0F + (0.5F * 239.0F / 240.0F))) < 1e-6F);
    CHECK(left[400] == 1.0F);
    context.update();
    CHECK(context.state(first) == RKAU_INSTANCE_STATE_ENDED);
    REQUIRE(context.recorder().received.size() == 1);
    CHECK(context.recorder().received[0].instance == first);
}

TEST_CASE("instance limit stop_quietest stops the instance that the game knows as quietest") {
    TestHost host;
    LimitContext context(host, "[events.swell]\nsounds = ['half.wav']\nmax_instances = 2\n"
                               "at_limit = 'stop_quietest'\nfade_in = 1\n");
    REQUIRE(context.ok());
    // The first instance starts at the update at 0.5 seconds of game time,
    // the second at 0.75: at 0.75 their fades in are at 0.25 and 0.
    const rkau_instance first = context.play("swell");
    context.update(0.5F);
    const rkau_instance second = context.play("swell");
    context.update(0.25F);
    const rkau_instance third = context.play("swell");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(first) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(context.state(second) == RKAU_INSTANCE_STATE_STOPPING);
    CHECK(context.state(third) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("instance limit stop_quietest compares random volumes, and stops the older of equals") {
    TestHost host;
    LimitContext context(host, "[events.random]\nsounds = ['half.wav']\nvolume_db = [-20, 0]\n"
                               "max_instances = 2\nat_limit = 'stop_quietest'\n"
                               "[events.fixed]\nsounds = ['half.wav']\n"
                               "max_instances = 2\nat_limit = 'stop_quietest'\n");
    REQUIRE(context.ok());
    // With the default seed, the PCG32 reference of tests/golden gives the
    // volumes -5.16 dB and -19.84 dB: the newer instance is quieter.
    const rkau_instance first = context.play("random");
    const rkau_instance second = context.play("random");
    context.update();
    context.play("random");
    CHECK(context.state(first) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(context.state(second) == RKAU_INSTANCE_STATE_STOPPING);
    // Equal volumes: the older one stops.
    const rkau_instance old = context.play("fixed");
    const rkau_instance young = context.play("fixed");
    context.play("fixed");
    CHECK(context.state(old) == RKAU_INSTANCE_STATE_STOPPING);
    CHECK(context.state(young) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("instance limit with no free voice gives the voice of the stopped instance at once") {
    TestHost host;
    LimitContext context(host,
                         "[events.step]\nsounds = ['half.wav']\nmax_instances = 1\n"
                         "at_limit = 'stop_oldest'\nfade_out = 1\n"
                         "[events.soft]\nsounds = ['quarter.wav']\nmax_instances = 1\n"
                         "at_limit = 'stop_oldest'\n",
                         1);
    REQUIRE(context.ok());
    const rkau_instance first = context.play("step");
    context.update();
    CHECK(context.render(10)[5] == 0.5F);
    const rkau_instance second = context.play("step");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(first) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.state(second) == RKAU_INSTANCE_STATE_PLAYING);
    context.update();
    REQUIRE(context.recorder().received.size() == 1);
    CHECK(context.recorder().received[0].instance == first);
    // The new instance plays from its start on the one voice.
    CHECK(context.render(10)[0] == 0.5F);
    // Another event of the same priority finds no voice.
    CHECK(context.play("soft") == 0);
    CHECK(context.last() == RKAU_ERROR_POOL_FULL);
}

TEST_CASE("a play with a higher priority takes the voice of the lowest priority, then quietest") {
    TestHost host;
    LimitContext context(host,
                         "[events.low_loud]\nsounds = ['half.wav']\npriority = 10\n"
                         "[events.low_soft]\nsounds = ['half.wav']\npriority = 10\n"
                         "volume_db = -6.0206\n"
                         "[events.middle]\nsounds = ['quarter.wav']\npriority = 100\n"
                         "[events.high]\nsounds = ['half.wav']\npriority = 200\n",
                         3);
    REQUIRE(context.ok());
    const rkau_instance middle = context.play("middle");
    // The soft instance is the newer one, so the choice is by volume, not
    // by age.
    const rkau_instance low_loud = context.play("low_loud");
    const rkau_instance low_soft = context.play("low_soft");
    context.update();
    CHECK(context.render(10)[5] == 1.0F);
    // An equal priority takes no voice.
    CHECK(context.play("low_loud") == 0);
    CHECK(context.last() == RKAU_ERROR_POOL_FULL);
    const rkau_instance high = context.play("high");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(low_soft) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.state(low_loud) == RKAU_INSTANCE_STATE_PLAYING);
    const rkau_instance high_two = context.play("high");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(low_loud) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.state(middle) == RKAU_INSTANCE_STATE_PLAYING);
    context.update();
    // middle + two high instances.
    CHECK(context.render(10)[5] == 1.25F);
    CHECK(context.recorder().received.size() == 2);
    CHECK(context.state(high) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(context.state(high_two) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("a play with a higher priority finds no voice when only equal priorities are left") {
    TestHost host;
    LimitContext context(host,
                         "[events.middle]\nsounds = ['quarter.wav']\npriority = 100\n"
                         "[events.high]\nsounds = ['half.wav']\npriority = 200\n",
                         1);
    REQUIRE(context.ok());
    const rkau_instance middle = context.play("middle");
    context.update();
    const rkau_instance high = context.play("high");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(middle) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.play("high") == 0);
    CHECK(context.last() == RKAU_ERROR_POOL_FULL);
    CHECK(context.state(high) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("a play with a higher priority takes the voice of the oldest of equal instances") {
    TestHost host;
    LimitContext context(host,
                         "[events.low]\nsounds = ['half.wav']\npriority = 0\n"
                         "[events.high]\nsounds = ['half.wav']\n",
                         2);
    REQUIRE(context.ok());
    const rkau_instance first = context.play("low");
    const rkau_instance second = context.play("low");
    context.update();
    context.play("high");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(first) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.state(second) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("a play that fails at a limit does not move the variant sequence on") {
    TestHost host;
    LimitContext context(host, "[events.step]\nsounds = ['half.wav', 'quarter.wav']\n"
                               "pick = 'sequence'\nmax_instances = 1\n");
    REQUIRE(context.ok());
    const rkau_instance first = context.play("step");
    CHECK(context.play("step") == 0);
    CHECK(context.last() == RKAU_ERROR_INSTANCE_LIMIT);
    REQUIRE(rkau_instance_stop(context.get(), first, 0.0F) == RKAU_OK);
    context.play("step");
    REQUIRE(context.last() == RKAU_OK);
    context.update();
    // The second play that started is the second variant.
    CHECK(context.render(10)[5] == 0.25F);
}

TEST_CASE("a stolen voice plays nothing more when the instance that took it never starts") {
    TestHost host;
    LimitContext context(host,
                         "[events.low]\nsounds = ['half.wav']\nloop = true\npriority = 10\n"
                         "[events.high]\nsounds = ['half.wav']\npriority = 200\n",
                         1);
    REQUIRE(context.ok());
    const rkau_instance low = context.play("low");
    context.update();
    CHECK(context.render(10)[5] == 0.5F);
    const rkau_instance high = context.play("high");
    REQUIRE(context.last() == RKAU_OK);
    REQUIRE(rkau_instance_stop(context.get(), high, 0.0F) == RKAU_OK);
    context.update();
    CHECK(context.state(low) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.state(high) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.recorder().received.size() == 2);
    const std::vector<float> left = context.render(512);
    CHECK(*std::ranges::max_element(left) == 0.0F);
    // The voice is free and works for the next play.
    context.play("high");
    REQUIRE(context.last() == RKAU_OK);
    context.update();
    CHECK(context.render(10)[5] == 0.5F);
}

TEST_CASE("a voice that changes owner twice before an update plays only the last sound") {
    TestHost host;
    LimitContext context(host,
                         "[events.low]\nsounds = ['half.wav']\nloop = true\npriority = 10\n"
                         "[events.middle]\nsounds = ['quarter.wav']\npriority = 100\n"
                         "[events.high]\nsounds = ['quarter.wav']\npriority = 200\n",
                         1);
    REQUIRE(context.ok());
    context.play("low");
    context.update();
    const rkau_instance middle = context.play("middle");
    const rkau_instance high = context.play("high");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(middle) == RKAU_INSTANCE_STATE_ENDED);
    REQUIRE(rkau_instance_stop(context.get(), high, 0.0F) == RKAU_OK);
    context.update();
    const std::vector<float> left = context.render(512);
    CHECK(*std::ranges::max_element(left) == 0.0F);
}

TEST_CASE("instance get_state rejects a handle of a slot generation that play never gave") {
    TestHost host;
    LimitContext context(host, "[events.a]\nsounds = ['half.wav']\n");
    REQUIRE(context.ok());
    rkau_instance_state state = 77;
    // Slot 5 never played: its first handle would have generation 1.
    CHECK(rkau_instance_get_state(context.get(), (std::uint64_t{1} << 32U) | 5U, &state) ==
          RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
    const rkau_instance instance = context.play("a");
    // The same slot with a later generation.
    const rkau_instance future = instance + (std::uint64_t{1000} << 32U);
    CHECK(rkau_instance_get_state(context.get(), future, &state) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_stop(context.get(), future, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_instance_get_state(context.get(), instance, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_PLAYING);
    // After the end, the handle gives ENDED, and the next generation of the
    // free slot is not given yet.
    REQUIRE(rkau_instance_stop(context.get(), instance, 0.0F) == RKAU_OK);
    context.update();
    CHECK(rkau_instance_get_state(context.get(), instance, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
    CHECK(rkau_instance_get_state(context.get(), instance + (std::uint64_t{1} << 32U), &state) ==
          RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("the voice steal counts the fade out of a stopping instance in game time") {
    const auto stolen_after = [](float stop_update, float later_update) {
        TestHost host;
        LimitContext context(host,
                             "[events.loud]\nsounds = ['half.wav']\npriority = 0\nfade_out = 1\n"
                             "[events.soft]\nsounds = ['half.wav']\npriority = 0\n"
                             "volume_db = -6.0206\n"
                             "[events.high]\nsounds = ['half.wav']\n",
                             2);
        const rkau_instance loud = context.play("loud");
        const rkau_instance soft = context.play("soft");
        context.update();
        rkau_instance_stop(context.get(), loud, RKAU_FADE_EVENT);
        // The fade starts when this update sends the stop to the mixer.
        context.update(stop_update);
        context.update(later_update);
        return steal_victim(context, loud, "loud", soft, "soft");
    };
    // A fade of 1 second, 0.75 seconds after the update that sent it, is at
    // 0.25: quieter than the soft instance at 0.5.
    CHECK(stolen_after(0.5F, 0.75F) == "loud");
    // 0.25 seconds after that update it is at 0.75: louder.
    CHECK(stolen_after(0.5F, 0.25F) == "soft");
}

TEST_CASE("the voice steal counts a stop whose command waits as still at full volume") {
    TestHost host;
    LimitContext context(host,
                         "[events.loud]\nsounds = ['half.wav']\npriority = 0\nfade_out = 1\n"
                         "[events.soft]\nsounds = ['half.wav']\npriority = 0\n"
                         "volume_db = -6.0206\n"
                         "[events.high]\nsounds = ['half.wav']\n",
                         2);
    REQUIRE(context.ok());
    const rkau_instance loud = context.play("loud");
    const rkau_instance soft = context.play("soft");
    context.update(0.75F);
    // The fade starts only at the next update, so the loud instance is
    // still louder than the soft one.
    REQUIRE(rkau_instance_stop(context.get(), loud, RKAU_FADE_EVENT) == RKAU_OK);
    context.play("high");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(soft) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.state(loud) == RKAU_INSTANCE_STATE_STOPPING);
}

TEST_CASE("the voice steal counts a stop with no fade as silent before the next update") {
    TestHost host;
    LimitContext context(host,
                         "[events.loud]\nsounds = ['half.wav']\npriority = 0\n"
                         "[events.soft]\nsounds = ['half.wav']\npriority = 0\n"
                         "volume_db = -6.0206\n"
                         "[events.high]\nsounds = ['half.wav']\n",
                         2);
    REQUIRE(context.ok());
    const rkau_instance loud = context.play("loud");
    const rkau_instance soft = context.play("soft");
    context.update();
    REQUIRE(rkau_instance_stop(context.get(), loud, 0.0F) == RKAU_OK);
    context.play("high");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(loud) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.state(soft) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("instance limit with no free voice takes a lower priority voice and fades the victim") {
    TestHost host;
    LimitContext context(host,
                         "[events.step]\nsounds = ['half.wav']\nmax_instances = 1\n"
                         "at_limit = 'stop_oldest'\nfade_out = 0.005\n"
                         "[events.ambience]\nsounds = ['quarter.wav']\npriority = 0\n",
                         2);
    REQUIRE(context.ok());
    const rkau_instance ambience = context.play("ambience");
    const rkau_instance first = context.play("step");
    context.update();
    const rkau_instance second = context.play("step");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(ambience) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.state(first) == RKAU_INSTANCE_STATE_STOPPING);
    CHECK(context.state(second) == RKAU_INSTANCE_STATE_PLAYING);
    context.update();
    // The old step fades out over 240 frames next to the new one.
    const std::vector<float> left = context.render(480);
    CHECK(std::fabs(left[0] - (0.5F + (0.5F * 239.0F / 240.0F))) < 1e-6F);
    CHECK(left[400] == 0.5F);
}

TEST_CASE("the voice steal follows a fade out that the host restarts at each update") {
    TestHost host;
    LimitContext context(host,
                         "[events.loud]\nsounds = ['half.wav']\nloop = true\npriority = 0\n"
                         "fade_out = 1\n"
                         "[events.soft]\nsounds = ['half.wav']\nloop = true\npriority = 0\n"
                         "volume_db = -6.0206\n"
                         "[events.high]\nsounds = ['half.wav']\n",
                         2);
    REQUIRE(context.ok());
    const rkau_instance loud = context.play("loud");
    const rkau_instance soft = context.play("soft");
    context.update();
    // A game that calls stop at each frame: each stop starts a new fade from
    // the volume at that time, so the volume keeps going down.
    for (int frame = 0; frame < 60; ++frame) {
        rkau_instance_stop(context.get(), loud, RKAU_FADE_EVENT);
        context.update(1.0F / 60.0F);
        static_cast<void>(context.render(800));
    }
    // Each fade loses 1/60 of the volume: (59/60)^59 is about 0.37 of 1,
    // below the soft instance at 0.5.
    context.play("high");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(loud) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.state(soft) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("the voice steal counts the fade in up to the update that sends a stop") {
    // The fade in goes on to 0.75 until the update that sends the stop; 0.1
    // seconds later the fade out is at 0.75 x 0.9 = 0.675: above a soft
    // instance at 0.5, below one at 0.7.
    const auto stolen_with_soft_at = [](const char* soft_db) {
        TestHost host;
        LimitContext context(host,
                             std::string("[events.swell]\nsounds = ['half.wav']\npriority = 0\n"
                                         "fade_in = 1\nfade_out = 1\n"
                                         "[events.soft]\nsounds = ['half.wav']\npriority = 0\n"
                                         "volume_db = ") +
                                 soft_db + "\n[events.high]\nsounds = ['half.wav']\n",
                             2);
        const rkau_instance swell = context.play("swell");
        const rkau_instance soft = context.play("soft");
        context.update();
        context.update(0.25F);
        rkau_instance_stop(context.get(), swell, RKAU_FADE_EVENT);
        context.update(0.5F);
        context.update(0.1F);
        return steal_victim(context, swell, "swell", soft, "soft");
    };
    CHECK(stolen_with_soft_at("-6.0206") == "soft");
    CHECK(stolen_with_soft_at("-3.098") == "swell");
}

TEST_CASE("instance limit with no fade out and no free voice keeps a lower priority voice") {
    TestHost host;
    LimitContext context(host,
                         "[events.step]\nsounds = ['half.wav']\nmax_instances = 1\n"
                         "at_limit = 'stop_oldest'\n"
                         "[events.ambience]\nsounds = ['quarter.wav']\nloop = true\n"
                         "priority = 0\n",
                         2);
    REQUIRE(context.ok());
    const rkau_instance ambience = context.play("ambience");
    const rkau_instance first = context.play("step");
    context.update();
    const rkau_instance second = context.play("step");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(first) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.state(ambience) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(context.state(second) == RKAU_INSTANCE_STATE_PLAYING);
    context.update();
    CHECK(context.render(10)[5] == 0.75F);
}

TEST_CASE("an instance in a slot of a stopped instance starts at full volume for a voice steal") {
    TestHost host;
    LimitContext context(host,
                         "[events.loud]\nsounds = ['half.wav']\npriority = 0\n"
                         "[events.soft]\nsounds = ['half.wav']\npriority = 0\n"
                         "volume_db = -6.0206\n"
                         "[events.high]\nsounds = ['half.wav']\n",
                         2);
    REQUIRE(context.ok());
    const rkau_instance old = context.play("loud");
    context.update();
    REQUIRE(rkau_instance_stop(context.get(), old, 0.0F) == RKAU_OK);
    context.update();
    static_cast<void>(context.render(10));
    context.update();
    REQUIRE(context.state(old) == RKAU_INSTANCE_STATE_ENDED);
    // The new loud instance takes the free slot of the old one.
    const rkau_instance loud = context.play("loud");
    REQUIRE((loud & 0xFFFFFFFFU) == (old & 0xFFFFFFFFU));
    const rkau_instance soft = context.play("soft");
    context.update();
    context.play("high");
    REQUIRE(context.last() == RKAU_OK);
    CHECK(context.state(soft) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(context.state(loud) == RKAU_INSTANCE_STATE_PLAYING);
}
