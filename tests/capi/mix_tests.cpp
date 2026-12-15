// Tests of the mix through the C API: the mix file, the bus tree, the bus
// filters, the limiter and bus pause.
#include "global_new_counter.hpp"
#include "golden_wav.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "tone_measure.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::butterworth_gain;
using rakit::test::decibels;
using rakit::test::FilterShape;
using rakit::test::matches_golden_wav;
using rakit::test::TestHost;
using rakit::test::WavAudio;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

constexpr double sample_rate = 48000.0;
// The bus ramps: 5 ms at 48 kHz.
constexpr std::size_t ramp_frames = 240;

// The value of frame `frame` of a sine of `frequency` Hz and `amplitude`, as
// a float WAV file stores it.
float sine_at(double frequency, double amplitude, std::size_t frame) {
    return static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * frequency *
                                                   static_cast<double>(frame) / sample_rate));
}

// A float mono WAV file of a sine.
std::string tone_wav(double frequency, double amplitude, std::size_t frames) {
    return rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32},
                                 rakit::test::sine(frames, 1, frequency, amplitude));
}

// The value of frame `frame` of ramp.wav: it tells the play position.
float ramp_at(std::size_t frame) {
    return static_cast<float>(static_cast<double>(frame + 1) * 1e-5);
}

// A float mono WAV file whose frame i has the value (i + 1) / 100000.
std::string ramp_wav(std::size_t frames) {
    std::vector<double> samples(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        samples[frame] = static_cast<double>(ramp_at(frame));
    }
    return rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32}, samples);
}

// A context of a test host with the sound files tone.wav (1 kHz, 0.5, one
// second), high.wav (4 kHz, 0.5, one second) and ramp.wav (one second).
class MixContext {
  public:
    explicit MixContext(std::uint32_t channels = 2) : channel_count(channels) {
        host.files.add("tone.wav", tone_wav(1000.0, 0.5, 48000));
        host.files.add("high.wav", tone_wav(4000.0, 0.5, 48000));
        host.files.add("ramp.wav", ramp_wav(48000));
        rkau_context_desc desc = host.context_desc();
        desc.channel_count = channels;
        rkau_context_create(&desc, &context);
    }
    ~MixContext() { rkau_context_destroy(context); }
    MixContext(const MixContext&) = delete;
    MixContext& operator=(const MixContext&) = delete;
    MixContext(MixContext&&) = delete;
    MixContext& operator=(MixContext&&) = delete;

    [[nodiscard]] rkau_context* get() const noexcept { return context; }

    rkau_result load_mix(std::string_view toml, const std::string& path = "mix.toml") {
        host.files.add(path, std::string(toml));
        return rkau_mix_load(context, path.data(), path.size());
    }

    rkau_result load_events(std::string_view toml, const std::string& path = "events.toml") {
        host.files.add(path, std::string(toml));
        return rkau_event_file_load(context, path.data(), path.size());
    }

    [[nodiscard]] rkau_bus_id bus(std::string_view name) const {
        rkau_bus_id bus = 0;
        rkau_bus_find(context, name.data(), name.size(), &bus);
        return bus;
    }

    [[nodiscard]] rkau_instance play(std::string_view name) const {
        rkau_event_id event = 0;
        rkau_instance instance = 0;
        if (rkau_event_find(context, name.data(), name.size(), &event) == RKAU_OK) {
            rkau_event_play(context, event, &instance);
        }
        return instance;
    }

    void update() const { rkau_context_update(context, 0.0F); }

    // Renders `frames` frames and gives all channels, interleaved.
    [[nodiscard]] std::vector<float> render(std::size_t frames) const {
        std::vector<float> samples(frames * channel_count, 99.0F);
        rkau_context_render(context, samples.data(), static_cast<std::uint32_t>(frames));
        return samples;
    }

    // Renders `frames` frames that the test does not look at.
    void skip(std::size_t frames) const { static_cast<void>(render(frames)); }

    // Renders `frames` frames and gives the left channel.
    [[nodiscard]] std::vector<float> render_left(std::size_t frames) const {
        const std::vector<float> all = render(frames);
        std::vector<float> left;
        left.reserve(frames);
        for (std::size_t sample = 0; sample < all.size(); sample += channel_count) {
            left.push_back(all[sample]);
        }
        return left;
    }

    TestHost host;
    rkau_context* context = nullptr;
    std::uint32_t channel_count = 2;
};

// The amplitude of the `frequency` part of `samples`, which start at frame
// `first` and have a whole number of periods.
double amplitude_at(const std::vector<float>& samples, double frequency, std::size_t first) {
    return rakit::test::amplitude_of(samples, frequency, first, sample_rate);
}

// The left channel of ramp.wav after a resume from frame `position`: the
// volume goes from 1/240 up to 1 over the ramp.
std::vector<float> expected_resume(std::size_t position, std::size_t frames) {
    std::vector<float> expected(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        const float volume =
            std::min(static_cast<float>(frame + 1) / static_cast<float>(ramp_frames), 1.0F);
        expected[frame] = ramp_at(position + frame) * volume;
    }
    return expected;
}

// The largest step between two frames that follow each other.
float largest_step(const std::vector<float>& samples) {
    float step = 0.0F;
    for (std::size_t index = 1; index < samples.size(); ++index) {
        step = std::max(step, std::abs(samples[index] - samples[index - 1]));
    }
    return step;
}

std::size_t count_differences(const std::vector<float>& actual, const std::vector<float>& expected,
                              float tolerance) {
    std::size_t differences = 0;
    for (std::size_t index = 0; index < actual.size() && index < expected.size(); ++index) {
        if (std::abs(actual[index] - expected[index]) > tolerance) {
            ++differences;
        }
    }
    return differences + (actual.size() > expected.size() ? actual.size() - expected.size()
                                                          : expected.size() - actual.size());
}

constexpr std::string_view game_and_menu_mix = "[bus.game]\n"
                                               "[bus.steps]\n"
                                               "parent = 'game'\n"
                                               "[bus.menu]\n";

constexpr std::string_view game_and_menu_events = "[events.step]\n"
                                                  "sounds = ['ramp.wav']\n"
                                                  "bus = 'steps'\n"
                                                  "[events.click]\n"
                                                  "sounds = ['tone.wav']\n"
                                                  "bus = 'menu'\n"
                                                  "[events.ambience]\n"
                                                  "sounds = ['tone.wav']\n"
                                                  "bus = 'game'\n";

} // namespace

TEST_CASE("mix bus tree: a sine on a child bus at -6 dB under a parent at -6 dB plays at -12 dB") {
    MixContext context;
    REQUIRE(context.load_mix("[bus.sfx]\nvolume_db = -6\n"
                             "[bus.steps]\nparent = 'sfx'\nvolume_db = -6\n") == RKAU_OK);
    REQUIRE(context.load_events("[events.step]\nsounds = ['tone.wav']\nbus = 'steps'\n") ==
            RKAU_OK);
    CHECK(context.host.diagnostics.text().empty());
    REQUIRE(context.play("step") != 0);
    context.update();
    const std::vector<float> output = context.render(4800);
    // -12 dB is a gain of 10^(-12 / 20) = 0.251189.
    std::vector<float> expected(std::size_t{4800} * 2);
    for (std::size_t frame = 0; frame < 4800; ++frame) {
        expected[frame * 2] =
            static_cast<float>(static_cast<double>(sine_at(1000.0, 0.5, frame)) * 0.2511886432);
        expected[(frame * 2) + 1] = expected[frame * 2];
    }
    CHECK(count_differences(output, expected, 1e-6F) == 0);
}

TEST_CASE("mix bus tree adds the voices of a bus and the output of its children") {
    MixContext context;
    REQUIRE(context.load_mix(game_and_menu_mix) == RKAU_OK);
    REQUIRE(context.load_events(std::string(game_and_menu_events) +
                                "[events.top]\nsounds = ['ramp.wav']\n") == RKAU_OK);
    // "ambience" on game, "step" on steps (a child of game), "click" on
    // menu, and "top" on master.
    for (const std::string_view name : {"ambience", "step", "click", "top"}) {
        REQUIRE(context.play(name) != 0);
    }
    context.update();
    const std::vector<float> left = context.render_left(1000);
    std::vector<float> expected(1000);
    for (std::size_t frame = 0; frame < expected.size(); ++frame) {
        expected[frame] = (2.0F * sine_at(1000.0, 0.5, frame)) + (2.0F * ramp_at(frame));
    }
    CHECK(count_differences(left, expected, 1e-6F) == 0);
}

TEST_CASE("mix events route to their bus, and each bus applies its own filter") {
    MixContext context;
    REQUIRE(context.load_mix("[bus.muffled]\nlow_pass_hz = 1000\n"
                             "[bus.thin]\nhigh_pass_hz = 8000\n") == RKAU_OK);
    REQUIRE(context.load_events("[events.muffled]\nsounds = ['high.wav']\nbus = 'muffled'\n"
                                "[events.thin]\nsounds = ['high.wav']\nbus = 'thin'\n"
                                "[events.clear]\nsounds = ['high.wav']\n") == RKAU_OK);
    struct Case {
        std::string_view event;
        double gain;
    };
    const std::array<Case, 3> cases = {
        Case{
            .event = "muffled",
            .gain = butterworth_gain(FilterShape::low_pass, 4000.0, 1000.0, sample_rate),
        },
        Case{
            .event = "thin",
            .gain = butterworth_gain(FilterShape::high_pass, 4000.0, 8000.0, sample_rate),
        },
        Case{.event = "clear", .gain = 1.0},
    };
    for (const auto& item : cases) {
        const rkau_instance instance = context.play(item.event);
        REQUIRE(instance != 0);
        context.update();
        // After 0.2 seconds the filter has settled; 0.1 seconds is a whole
        // number of periods.
        context.skip(9600);
        const std::vector<float> left = context.render_left(4800);
        CHECK(std::abs(decibels(amplitude_at(left, 4000.0, 9600) / 0.5) - decibels(item.gain)) <
              0.05);
        rkau_instance_stop(context.get(), instance, 0.0F);
        context.update();
        // The filter tail dies away before the next case.
        context.skip(48000);
        context.update();
    }
}

TEST_CASE("mix without a file has only the master bus, which has an id and can pause") {
    MixContext context;
    CHECK(context.bus("master") == 1);
    rkau_bus_id bus = 99;
    CHECK(rkau_bus_find(context.get(), "music", 5, &bus) == RKAU_ERROR_NOT_FOUND);
    CHECK(bus == 0);
    CHECK(rkau_bus_set_paused(context.get(), 1, 1) == RKAU_OK);
    CHECK(rkau_bus_set_paused(context.get(), 2, 1) == RKAU_ERROR_INVALID_ARGUMENT);
    REQUIRE(context.load_events("[events.tone]\nsounds = ['tone.wav']\n") == RKAU_OK);
    REQUIRE(context.play("tone") != 0);
    context.update();
    context.skip(ramp_frames);
    const std::vector<float> paused = context.render(4800);
    CHECK(std::ranges::all_of(paused, [](float sample) { return sample == 0.0F; }));
}

TEST_CASE("mix load finds each bus, and the master bus keeps its id") {
    MixContext context;
    REQUIRE(context.load_mix("[bus.music]\n[bus.sfx]\n[bus.steps]\nparent = 'sfx'\n") == RKAU_OK);
    CHECK(context.bus("master") == 1);
    const rkau_bus_id music = context.bus("music");
    const rkau_bus_id sfx = context.bus("sfx");
    const rkau_bus_id steps = context.bus("steps");
    CHECK(music != 0);
    CHECK(sfx != 0);
    CHECK(steps != 0);
    CHECK(music != sfx);
    CHECK(sfx != steps);
    CHECK(music != steps);
    CHECK(music != 1);
    CHECK(rkau_bus_set_paused(context.get(), steps, 1) == RKAU_OK);
    CHECK(rkau_bus_set_paused(context.get(), 5, 1) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("mix bus find and set paused reject bad arguments") {
    const MixContext context;
    rkau_bus_id bus = 7;
    CHECK(rkau_bus_find(nullptr, "master", 6, &bus) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(bus == 0);
    CHECK(rkau_bus_find(context.get(), "master", 6, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    bus = 7;
    CHECK(rkau_bus_find(context.get(), nullptr, 1, &bus) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(bus == 0);
    CHECK(rkau_bus_find(context.get(), nullptr, 0, &bus) == RKAU_ERROR_NOT_FOUND);
    CHECK(rkau_bus_set_paused(nullptr, 1, 1) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_bus_set_paused(context.get(), 0, 1) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_bus_set_paused(context.get(), 1, 2) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_mix_load(nullptr, "mix.toml", 8) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_mix_load(context.get(), nullptr, 8) == RKAU_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("mix load rejects a second mix and keeps the first") {
    MixContext context;
    REQUIRE(context.load_mix("[bus.music]\n") == RKAU_OK);
    CHECK(context.load_mix("[bus.sfx]\n", "other.toml") == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(context.bus("music") != 0);
    CHECK(context.bus("sfx") == 0);
}

TEST_CASE("mix load with an error changes nothing and reports the file, line and column") {
    MixContext context;
    CHECK(context.load_mix("[bus.steps]\nparent = 'sfx'\n") == RKAU_ERROR_INVALID_FILE);
    CHECK(context.host.diagnostics.text() == "error mix.toml:2:10 unknown parent bus 'sfx'\n");
    CHECK(context.bus("steps") == 0);
    CHECK(context.load_mix("[bus.a]\nvolume_db = = 1\n", "broken.toml") == RKAU_ERROR_INVALID_FILE);
    CHECK(context.host.diagnostics.text().contains("error broken.toml:2:13 "));
    CHECK(rkau_mix_load(context.get(), "missing.toml", 12) == RKAU_ERROR_FILE_READ);
    CHECK(context.host.diagnostics.text().contains(
        "error missing.toml:0:0 the host cannot give the file\n"));
    // After the failures, a good mix loads.
    CHECK(context.load_mix("[bus.sfx]\n[bus.steps]\nparent = 'sfx'\n", "good.toml") == RKAU_OK);
    CHECK(context.bus("steps") != 0);
}

TEST_CASE("mix load needs a file interface") {
    TestHost host;
    rkau_context_desc desc = host.context_desc();
    desc.files = rkau_file_interface{};
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    CHECK(rkau_mix_load(context, "mix.toml", 8) == RKAU_ERROR_INVALID_ARGUMENT);
    rkau_context_destroy(context);
}

TEST_CASE("mix event whose bus is not in the mix plays on master, with a warning at mix load") {
    MixContext context;
    // Before the mix, an unknown bus gives no warning: the mix is not known.
    REQUIRE(context.load_events("[events.lost]\nsounds = ['tone.wav']\nbus = 'musik'\n"
                                "[events.song]\nsounds = ['tone.wav']\nbus = 'music'\n") ==
            RKAU_OK);
    CHECK(context.host.diagnostics.text().empty());
    REQUIRE(context.load_mix("[bus.master]\nvolume_db = -6\n[bus.music]\nvolume_db = -20\n") ==
            RKAU_OK);
    CHECK(context.host.diagnostics.text() ==
          "warning events.toml:3:7 the bus 'musik' of the event 'lost' is not in the mix; the "
          "event plays on the master bus\n");
    // After the mix, the warning comes at the event load.
    REQUIRE(context.load_events("[events.late]\nsounds = ['tone.wav']\nbus = 'sfx'\n",
                                "late.toml") == RKAU_OK);
    CHECK(context.host.diagnostics.text().contains(
        "warning late.toml:3:7 the bus 'sfx' of the event 'late' is not in the mix; the "
        "event plays on the master bus\n"));
    // "lost" and "late" play on master at -6 dB; "song" found its bus at the
    // mix load and plays at -26 dB.
    struct Case {
        std::string_view event;
        double gain_db;
    };
    const std::array<Case, 3> cases = {
        Case{.event = "lost", .gain_db = -6.0},
        Case{.event = "late", .gain_db = -6.0},
        Case{.event = "song", .gain_db = -26.0},
    };
    // The volume of master ramps after the update that sends the mix.
    context.update();
    context.skip(ramp_frames);
    for (const auto& item : cases) {
        const rkau_instance instance = context.play(item.event);
        REQUIRE(instance != 0);
        context.update();
        const std::vector<float> left = context.render_left(4800);
        CHECK(std::abs(decibels(amplitude_at(left, 1000.0, 0) / 0.5) - item.gain_db) < 0.01);
        rkau_instance_stop(context.get(), instance, 0.0F);
        context.update();
    }
}

TEST_CASE("mix instances that play at the mix load stay on master, and its volume ramps") {
    MixContext context;
    REQUIRE(context.load_events("[events.tone]\nsounds = ['tone.wav']\nbus = 'music'\n") ==
            RKAU_OK);
    REQUIRE(context.play("tone") != 0);
    context.update();
    const std::vector<float> before = context.render_left(1000);
    REQUIRE(context.load_mix("[bus.master]\nvolume_db = -6\n[bus.music]\nvolume_db = -40\n") ==
            RKAU_OK);
    context.update();
    const std::vector<float> after = context.render_left(1000);
    // The volume of master goes from 1 to 10^(-6 / 20) in a straight line
    // over the ramp. The instance stays on master: not at -40 dB.
    const double target = std::pow(10.0, -6.0 / 20.0);
    std::size_t differences = 0;
    for (std::size_t frame = 0; frame < after.size(); ++frame) {
        const double gain =
            frame + 1 >= ramp_frames
                ? target
                : 1.0 + ((target - 1.0) * static_cast<double>(frame + 1) / ramp_frames);
        const double expected = static_cast<double>(sine_at(1000.0, 0.5, 1000 + frame)) * gain;
        if (std::abs(static_cast<double>(after[frame]) - expected) > 1e-5) {
            ++differences;
        }
    }
    CHECK(differences == 0);
    CHECK(before[999] != 0.0F);
}

TEST_CASE("mix memory has the mix tag and goes back to the host at destroy") {
    TestHost host;
    host.files.add("mix.toml", "[bus.music]\nlow_pass_hz = 500\n[bus.master.limiter]\n");
    const rkau_context_desc desc = host.context_desc();
    rkau_context* context = nullptr;
    REQUIRE(rkau_context_create(&desc, &context) == RKAU_OK);
    REQUIRE(rkau_mix_load(context, "mix.toml", 8) == RKAU_OK);
    CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_MIX) > 0);
    CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_TEMPORARY) == 0);
    rkau_context_destroy(context);
    CHECK(host.allocator.live_allocations() == 0);
    CHECK(host.allocator.errors() == 0);
}

TEST_CASE("mix load out of memory at each allocation changes nothing and leaks nothing") {
    constexpr std::string_view mix = "[bus.music]\nlow_pass_hz = 500\n"
                                     "[bus.sfx]\n[bus.steps]\nparent = 'sfx'\n"
                                     "[bus.master.limiter]\n";
    for (std::size_t allowed = 0;; ++allowed) {
        MixContext context;
        context.host.files.add("mix.toml", std::string(mix));
        const std::size_t live_before = context.host.allocator.live_allocations();
        context.host.allocator.fail_after(allowed);
        const rkau_result result = rkau_mix_load(context.get(), "mix.toml", 8);
        context.host.allocator.fail_after(1000000);
        if (result == RKAU_OK) {
            CHECK(context.bus("steps") != 0);
            CHECK(allowed > 5);
            break;
        }
        CHECK(result == RKAU_ERROR_OUT_OF_MEMORY);
        CHECK(context.host.allocator.live_allocations() == live_before);
        CHECK(context.bus("steps") == 0);
        // The context still works, and a later load works.
        CHECK(rkau_mix_load(context.get(), "mix.toml", 8) == RKAU_OK);
        CHECK(context.bus("steps") != 0);
    }
}

TEST_CASE("mix render with buses, filters and the limiter, and an unchanged update, allocate "
          "nothing") {
    MixContext context;
    REQUIRE(context.load_mix("[bus.music]\nlow_pass_hz = 500\n[bus.sfx]\nhigh_pass_hz = 200\n"
                             "[bus.steps]\nparent = 'sfx'\nvolume_db = -3\n"
                             "[bus.master.limiter]\n") == RKAU_OK);
    REQUIRE(context.load_events("[events.a]\nsounds = ['tone.wav']\nbus = 'music'\n"
                                "[events.b]\nsounds = ['high.wav']\nbus = 'steps'\n") == RKAU_OK);
    REQUIRE(context.play("a") != 0);
    REQUIRE(context.play("b") != 0);
    const rkau_bus_id sfx = context.bus("sfx");
    context.update();
    std::vector<float> output(std::size_t{512} * 2);
    rkau_context_render(context.get(), output.data(), 512);
    const std::size_t host_before = context.host.allocator.total_allocations();
    const std::size_t new_before = rakit::test::global_new_calls();
    for (int call = 0; call < 20; ++call) {
        rkau_context_render(context.get(), output.data(), 512);
        context.update();
        rkau_bus_set_paused(context.get(), sfx, static_cast<std::uint32_t>(call % 2));
        context.update();
    }
    CHECK(context.host.allocator.total_allocations() == host_before);
    CHECK(rakit::test::global_new_calls() == new_before);
}

TEST_CASE("mix limiter keeps the peaks of many loud voices under the ceiling (golden)") {
    MixContext context;
    // Eight tones, each at 0.8, all at once: a sum far above full scale.
    std::string events;
    for (int index = 0; index < 8; ++index) {
        const std::string name = "loud" + std::to_string(index);
        context.host.files.add(name + ".wav", tone_wav(110.0 * (index + 1), 0.8, 12000));
        events.append("[events.")
            .append(name)
            .append("]\nsounds = ['")
            .append(name)
            .append(".wav']\n");
    }
    REQUIRE(context.load_mix("[bus.master.limiter]\nceiling_db = -1\nrelease_ms = 50\n") ==
            RKAU_OK);
    REQUIRE(context.load_events(events) == RKAU_OK);
    for (int index = 0; index < 8; ++index) {
        REQUIRE(context.play("loud" + std::to_string(index)) != 0);
    }
    context.update();
    const WavAudio audio{
        .sample_rate = 48000,
        .channel_count = 2,
        .samples = context.render(14400),
    };
    const auto ceiling = static_cast<float>(std::pow(10.0, -1.0 / 20.0));
    CHECK(std::ranges::all_of(audio.samples,
                              [&](float sample) { return std::abs(sample) <= ceiling; }));
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "mix_limiter_loud_voices", audio));
}

TEST_CASE("mix limiter delays the output by 1.5 ms and passes a quiet sound unchanged") {
    MixContext context;
    REQUIRE(context.load_mix("[bus.master.limiter]\n") == RKAU_OK);
    REQUIRE(context.load_events("[events.tone]\nsounds = ['tone.wav']\n") == RKAU_OK);
    REQUIRE(context.play("tone") != 0);
    context.update();
    const std::vector<float> left = context.render_left(4800);
    std::vector<float> expected(4800);
    for (std::size_t frame = 72; frame < 4800; ++frame) {
        expected[frame] = sine_at(1000.0, 0.5, frame - 72);
    }
    CHECK(count_differences(left, expected, 0.0F) == 0);
}

TEST_CASE("mix filters of a bus work on each channel of a 5.1 output") {
    MixContext context(6);
    REQUIRE(context.load_mix("[bus.muffled]\nlow_pass_hz = 1000\n") == RKAU_OK);
    REQUIRE(context.load_events("[events.a]\nsounds = ['high.wav']\nbus = 'muffled'\n") == RKAU_OK);
    REQUIRE(context.play("a") != 0);
    context.update();
    context.skip(9600);
    const std::vector<float> all = context.render(4800);
    std::vector<float> right(4800);
    float others = 0.0F;
    for (std::size_t frame = 0; frame < 4800; ++frame) {
        right[frame] = all[(frame * 6) + 1];
        for (std::size_t channel = 2; channel < 6; ++channel) {
            others = std::max(others, std::abs(all[(frame * 6) + channel]));
        }
    }
    CHECK(std::abs(decibels(amplitude_at(right, 4000.0, 9600) / 0.5) -
                   decibels(butterworth_gain(FilterShape::low_pass, 4000.0, 1000.0, sample_rate))) <
          0.05);
    CHECK(others == 0.0F);
}

TEST_CASE(
    "mix bus pause makes the bus silent after a 5 ms ramp, and resumes at the same position") {
    MixContext context;
    REQUIRE(context.load_mix(game_and_menu_mix) == RKAU_OK);
    REQUIRE(context.load_events(game_and_menu_events) == RKAU_OK);
    REQUIRE(context.play("step") != 0);
    context.update();
    const std::vector<float> first = context.render_left(1000);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("steps"), 1) == RKAU_OK);
    context.update();
    const std::vector<float> paused = context.render_left(2000);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("steps"), 0) == RKAU_OK);
    context.update();
    const std::vector<float> resumed = context.render_left(1000);
    // Before the pause: frames 0 to 999 of the sound.
    std::vector<float> expected_first(1000);
    for (std::size_t frame = 0; frame < 1000; ++frame) {
        expected_first[frame] = ramp_at(frame);
    }
    CHECK(count_differences(first, expected_first, 1e-7F) == 0);
    // The pause: frames 1000 to 1239 with a volume from 1 down to 1/240,
    // then silence.
    std::vector<float> expected_paused(2000);
    for (std::size_t frame = 0; frame < ramp_frames; ++frame) {
        expected_paused[frame] = ramp_at(1000 + frame) * static_cast<float>(ramp_frames - frame) /
                                 static_cast<float>(ramp_frames);
    }
    CHECK(count_differences(paused, expected_paused, 1e-7F) == 0);
    // The resume: from frame 1240, with a volume from 1/240 up to 1.
    CHECK(count_differences(resumed, expected_resume(1240, 1000), 1e-7F) == 0);
}

TEST_CASE("mix bus pause of a parent pauses its children, and other buses play on") {
    MixContext context;
    REQUIRE(context.load_mix(game_and_menu_mix) == RKAU_OK);
    REQUIRE(context.load_events(game_and_menu_events) == RKAU_OK);
    REQUIRE(context.play("step") != 0);
    REQUIRE(context.play("ambience") != 0);
    context.update();
    context.skip(1000);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("game"), 1) == RKAU_OK);
    context.update();
    context.skip(ramp_frames);
    const std::vector<float> silent = context.render(2000);
    CHECK(std::ranges::all_of(silent, [](float sample) { return sample == 0.0F; }));
    const rkau_instance click = context.play("click");
    REQUIRE(click != 0);
    context.update();
    const std::vector<float> menu = context.render_left(4800);
    CHECK(std::abs(amplitude_at(menu, 1000.0, 0) - 0.5) < 1e-3);
}

TEST_CASE("mix bus pause starts at the next update") {
    MixContext context;
    REQUIRE(context.load_mix(game_and_menu_mix) == RKAU_OK);
    REQUIRE(context.load_events(game_and_menu_events) == RKAU_OK);
    REQUIRE(context.play("step") != 0);
    context.update();
    context.skip(100);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("steps"), 1) == RKAU_OK);
    const std::vector<float> still_playing = context.render_left(1000);
    CHECK(still_playing[999] == ramp_at(1099));
    context.update();
    context.skip(ramp_frames);
    CHECK(context.render_left(10)[0] == 0.0F);
}

TEST_CASE("mix new play on a paused bus starts paused and plays from its start after resume") {
    MixContext context;
    REQUIRE(context.load_mix(game_and_menu_mix) == RKAU_OK);
    REQUIRE(context.load_events(game_and_menu_events) == RKAU_OK);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("game"), 1) == RKAU_OK);
    context.update();
    context.skip(ramp_frames);
    const rkau_instance step = context.play("step");
    REQUIRE(step != 0);
    context.update();
    const std::vector<float> silent = context.render_left(2000);
    CHECK(std::ranges::all_of(silent, [](float sample) { return sample == 0.0F; }));
    context.update();
    rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
    CHECK(rkau_instance_get_state(context.get(), step, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_PLAYING);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("game"), 0) == RKAU_OK);
    context.update();
    const std::vector<float> resumed = context.render_left(500);
    CHECK(std::abs(resumed[0] - (ramp_at(0) / static_cast<float>(ramp_frames))) < 1e-9F);
    CHECK(std::abs(resumed[499] - ramp_at(499)) < 1e-7F);
}

namespace {

// What a play on the "game" bus does when the pause of the bus comes
// `frames_between` frames before it (0: in the same update).
struct PlayDuringPause {
    bool started = false;
    bool silent_while_paused = false;
    float first_frame_after_ramp_in = 0.0F;
};

PlayDuringPause play_during_pause(std::size_t frames_between) {
    PlayDuringPause result;
    MixContext context;
    if (context.load_mix(game_and_menu_mix) != RKAU_OK ||
        context.load_events(game_and_menu_events) != RKAU_OK ||
        rkau_bus_set_paused(context.get(), context.bus("game"), 1) != RKAU_OK) {
        return result;
    }
    if (frames_between > 0) {
        context.update();
        context.skip(frames_between - 1);
    }
    result.started = context.play("step") != 0;
    context.update();
    const std::vector<float> paused = context.render_left(1000);
    result.silent_while_paused =
        std::ranges::all_of(paused, [](float sample) { return sample == 0.0F; });
    rkau_bus_set_paused(context.get(), context.bus("game"), 0);
    context.update();
    context.skip(ramp_frames);
    result.first_frame_after_ramp_in = context.render_left(1)[0];
    return result;
}

} // namespace

TEST_CASE("mix new play during the pause ramp of its bus starts paused, from its first frame") {
    // The pause and the play in one update, in two updates with no render
    // between them, and with a part of the ramp rendered between them.
    for (const std::size_t frames_between : {std::size_t{0}, std::size_t{1}, std::size_t{100}}) {
        const PlayDuringPause result = play_during_pause(frames_between);
        CHECK(result.started);
        CHECK(result.silent_while_paused);
        // The voice played frames 0 to 239 in the ramp in.
        CHECK(std::abs(result.first_frame_after_ramp_in - ramp_at(ramp_frames)) < 1e-7F);
    }
}

namespace {

// The state of an instance that a fade stop of 2 s stops
// `frames_before_stop` frames after a pause of its bus (0: in the same
// update), one ramp later.
rkau_instance_state state_after_stop_in_pause(std::size_t frames_before_stop) {
    MixContext context;
    rkau_instance_state state = RKAU_INSTANCE_STATE_PLAYING;
    if (context.load_mix(game_and_menu_mix) != RKAU_OK ||
        context.load_events(game_and_menu_events) != RKAU_OK) {
        return state;
    }
    const rkau_instance step = context.play("step");
    context.update();
    context.skip(100);
    rkau_bus_set_paused(context.get(), context.bus("steps"), 1);
    if (frames_before_stop > 0) {
        context.update();
        context.skip(frames_before_stop);
    }
    rkau_instance_stop(context.get(), step, 2.0F);
    context.update();
    context.skip(ramp_frames);
    context.update();
    rkau_instance_get_state(context.get(), step, &state);
    return state;
}

} // namespace

TEST_CASE("mix fade stop in the update of a pause, or during its ramp, ends at the ramp end") {
    CHECK(state_after_stop_in_pause(0) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(state_after_stop_in_pause(100) == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("mix fade stop during a pause ramp keeps fading until the ramp ends") {
    MixContext context;
    REQUIRE(context.load_mix(game_and_menu_mix) == RKAU_OK);
    REQUIRE(context.load_events(game_and_menu_events) == RKAU_OK);
    const rkau_instance step = context.play("step");
    REQUIRE(step != 0);
    context.update();
    context.skip(100);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("steps"), 1) == RKAU_OK);
    REQUIRE(rkau_instance_stop(context.get(), step, 2.0F) == RKAU_OK);
    context.update();
    // In small blocks, as an audio callback renders: the voice still sounds
    // in the second block of the ramp.
    context.skip(64);
    context.update();
    rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
    CHECK(rkau_instance_get_state(context.get(), step, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_STOPPING);
    const std::vector<float> second = context.render_left(64);
    CHECK(std::ranges::all_of(second, [](float sample) { return sample > 0.0F; }));
    context.skip(ramp_frames - 128);
    context.update();
    CHECK(rkau_instance_get_state(context.get(), step, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("mix fade stop at the last frame of a pause ramp still plays that frame") {
    MixContext context;
    REQUIRE(context.load_mix(game_and_menu_mix) == RKAU_OK);
    REQUIRE(context.load_events(game_and_menu_events) == RKAU_OK);
    const rkau_instance step = context.play("step");
    REQUIRE(step != 0);
    context.update();
    context.skip(1000);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("steps"), 1) == RKAU_OK);
    context.update();
    context.skip(ramp_frames - 1);
    REQUIRE(rkau_instance_stop(context.get(), step, 2.0F) == RKAU_OK);
    context.update();
    const std::vector<float> last = context.render_left(2);
    // Frame 1239 of the sound at the last volume of the ramp, 1/240, times
    // the first frame of the 2 s stop fade.
    const float stop_fade = 1.0F - (1.0F / 96000.0F);
    CHECK(std::abs(last[0] - (ramp_at(1239) / static_cast<float>(ramp_frames) * stop_fade)) <
          1e-10F);
    CHECK(last[1] == 0.0F);
}

TEST_CASE("mix resume in small render blocks ramps in a straight line") {
    MixContext context;
    REQUIRE(context.load_mix(game_and_menu_mix) == RKAU_OK);
    REQUIRE(context.load_events(game_and_menu_events) == RKAU_OK);
    REQUIRE(context.play("step") != 0);
    context.update();
    context.skip(1000);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("steps"), 1) == RKAU_OK);
    context.update();
    context.skip(1000);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("steps"), 0) == RKAU_OK);
    context.update();
    std::vector<float> resumed;
    for (int block = 0; block < 5; ++block) {
        const std::vector<float> part = context.render_left(64);
        resumed.insert(resumed.end(), part.begin(), part.end());
    }
    CHECK(count_differences(resumed, expected_resume(1240, resumed.size()), 1e-7F) == 0);
}

TEST_CASE("mix load keeps a stopped master bus stopped, with no new ramp out") {
    MixContext context;
    REQUIRE(context.load_events("[events.tone]\nsounds = ['tone.wav']\n") == RKAU_OK);
    REQUIRE(context.play("tone") != 0);
    context.update();
    context.skip(1000);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("master"), 1) == RKAU_OK);
    context.update();
    context.skip(ramp_frames);
    REQUIRE(context.load_mix("[bus.music]\n") == RKAU_OK);
    context.update();
    const std::vector<float> after = context.render(1000);
    CHECK(std::ranges::all_of(after, [](float sample) { return sample == 0.0F; }));
}

TEST_CASE("mix stop of a paused voice ends it at once, also with a resume in the same update") {
    MixContext context;
    REQUIRE(context.load_mix(game_and_menu_mix) == RKAU_OK);
    REQUIRE(context.load_events(game_and_menu_events) == RKAU_OK);
    const rkau_instance step = context.play("step");
    REQUIRE(step != 0);
    context.update();
    context.skip(1000);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("steps"), 1) == RKAU_OK);
    context.update();
    context.skip(ramp_frames + 10);
    REQUIRE(rkau_instance_stop(context.get(), step, 2.0F) == RKAU_OK);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("steps"), 0) == RKAU_OK);
    context.update();
    const std::vector<float> after = context.render_left(4800);
    CHECK(std::ranges::all_of(after, [](float sample) { return sample == 0.0F; }));
    context.update();
    rkau_instance_state state = RKAU_INSTANCE_STATE_PLAYING;
    CHECK(rkau_instance_get_state(context.get(), step, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("mix stop of a voice on a stopped master ends it at once in the update of the mix load") {
    MixContext context;
    REQUIRE(context.load_events("[events.step]\nsounds = ['ramp.wav']\n") == RKAU_OK);
    const rkau_instance step = context.play("step");
    REQUIRE(step != 0);
    context.update();
    context.skip(1000);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("master"), 1) == RKAU_OK);
    context.update();
    context.skip(ramp_frames + 10);
    // The mix, the resume and the stop go to the audio thread together.
    REQUIRE(context.load_mix("[bus.music]\n") == RKAU_OK);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("master"), 0) == RKAU_OK);
    REQUIRE(rkau_instance_stop(context.get(), step, 2.0F) == RKAU_OK);
    context.update();
    const std::vector<float> after = context.render(4800);
    CHECK(std::ranges::all_of(after, [](float sample) { return sample == 0.0F; }));
    context.update();
    rkau_instance_state state = RKAU_INSTANCE_STATE_PLAYING;
    CHECK(rkau_instance_get_state(context.get(), step, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("mix stop of an instance that waits for the resume of its bus ends it at once") {
    MixContext context;
    REQUIRE(context.load_mix(game_and_menu_mix) == RKAU_OK);
    REQUIRE(context.load_events(game_and_menu_events) == RKAU_OK);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("game"), 1) == RKAU_OK);
    const rkau_instance step = context.play("step");
    REQUIRE(step != 0);
    context.update();
    context.skip(10);
    REQUIRE(rkau_instance_stop(context.get(), step, 2.0F) == RKAU_OK);
    context.update();
    context.skip(1);
    context.update();
    rkau_instance_state state = RKAU_INSTANCE_STATE_PLAYING;
    CHECK(rkau_instance_get_state(context.get(), step, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("mix bus pause keeps the filters running, so their sound dies away") {
    MixContext context;
    REQUIRE(context.load_mix("[bus.deep]\nlow_pass_hz = 20\n") == RKAU_OK);
    // A full-scale constant level: the low-pass filter rings after it.
    context.host.files.add("level.wav",
                           rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32},
                                                 std::vector<double>(48000, 0.9)));
    REQUIRE(context.load_events("[events.rumble]\nsounds = ['level.wav']\nbus = 'deep'\n") ==
            RKAU_OK);
    REQUIRE(context.play("rumble") != 0);
    context.update();
    context.skip(24000);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("deep"), 1) == RKAU_OK);
    context.update();
    const std::vector<float> tail = context.render_left(4800);
    // After the 5 ms ramp, the voice is silent, but the filter output still
    // falls from its level.
    CHECK(std::abs(tail[ramp_frames + 10]) > 0.1F);
    CHECK(std::abs(tail[4799]) < std::abs(tail[ramp_frames + 10]));
    // Later it is silence.
    context.skip(std::size_t{48000} * 4);
    const std::vector<float> later = context.render_left(256);
    CHECK(std::ranges::all_of(later, [](float sample) { return sample == 0.0F; }));
}

TEST_CASE("mix stop of an instance on a paused bus ends it at once") {
    MixContext context;
    REQUIRE(context.load_mix(game_and_menu_mix) == RKAU_OK);
    REQUIRE(context.load_events(game_and_menu_events) == RKAU_OK);
    const rkau_instance step = context.play("step");
    REQUIRE(step != 0);
    context.update();
    context.skip(100);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("steps"), 1) == RKAU_OK);
    context.update();
    context.skip(ramp_frames + 10);
    REQUIRE(rkau_instance_stop(context.get(), step, 2.0F) == RKAU_OK);
    context.update();
    context.skip(1);
    context.update();
    rkau_instance_state state = RKAU_INSTANCE_STATE_PLAYING;
    CHECK(rkau_instance_get_state(context.get(), step, &state) == RKAU_OK);
    CHECK(state == RKAU_INSTANCE_STATE_ENDED);
}

TEST_CASE("mix bus pause and resume do not click") {
    MixContext context;
    REQUIRE(context.load_mix(game_and_menu_mix) == RKAU_OK);
    REQUIRE(context.load_events(game_and_menu_events) == RKAU_OK);
    REQUIRE(context.play("ambience") != 0);
    context.update();
    std::vector<float> output = context.render_left(1000);
    const rkau_bus_id game = context.bus("game");
    // A pause and a resume, and a resume in the middle of the ramp out.
    for (const std::uint32_t paused : {1U, 0U, 1U, 0U}) {
        REQUIRE(rkau_bus_set_paused(context.get(), game, paused) == RKAU_OK);
        context.update();
        const std::vector<float> part = context.render_left(paused == 1 ? 100 : 1000);
        output.insert(output.end(), part.begin(), part.end());
    }
    // The largest step of the tone itself is 0.5 * 2 pi * 1000 / 48000; the
    // ramp adds at most 0.5 / 240.
    const auto tone_step = static_cast<float>(0.5 * 2.0 * std::numbers::pi * 1000.0 / sample_rate);
    CHECK(largest_step(output) <= tone_step + (0.5F / static_cast<float>(ramp_frames)) + 1e-6F);
}

TEST_CASE("mix pause of master before the mix load stays after it") {
    MixContext context;
    REQUIRE(context.load_events("[events.tone]\nsounds = ['tone.wav']\n") == RKAU_OK);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("master"), 1) == RKAU_OK);
    context.update();
    context.skip(ramp_frames);
    REQUIRE(context.load_mix("[bus.master]\nvolume_db = -6\n") == RKAU_OK);
    REQUIRE(context.play("tone") != 0);
    context.update();
    const std::vector<float> silent = context.render(2000);
    CHECK(std::ranges::all_of(silent, [](float sample) { return sample == 0.0F; }));
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("master"), 0) == RKAU_OK);
    context.update();
    context.skip(ramp_frames);
    const std::vector<float> left = context.render_left(4800);
    CHECK(std::abs(decibels(amplitude_at(left, 1000.0, ramp_frames) / 0.5) + 6.0) < 0.01);
}

namespace {

// A host whose callbacks call the C API: the diagnostics callback of a load
// and the notification callback of an update.
struct ReentrantHost {
    TestHost host;
    rkau_context* context = nullptr;
    std::vector<rkau_result> results;

    static void report(void* user_data, const rkau_diagnostic* /*diagnostic*/) {
        auto& self = *static_cast<ReentrantHost*>(user_data);
        self.results.push_back(rkau_mix_load(self.context, "mix.toml", 8));
        self.results.push_back(rkau_context_destroy(self.context));
        rkau_bus_id bus = 0;
        self.results.push_back(rkau_bus_find(self.context, "master", 6, &bus));
        self.results.push_back(rkau_bus_set_paused(self.context, bus, 0));
    }

    static void notify(void* user_data, const rkau_notification* /*notification*/) {
        auto& self = *static_cast<ReentrantHost*>(user_data);
        self.results.push_back(rkau_mix_load(self.context, "mix.toml", 8));
        self.results.push_back(rkau_bus_set_paused(self.context, 1, 0));
    }
};

} // namespace

TEST_CASE("mix load from a callback of a load or an update gives an error and does nothing") {
    ReentrantHost reentrant;
    reentrant.host.files.add("mix.toml", "[bus.music]\nunknown = 1\n");
    reentrant.host.files.add("events.toml", "[events.short]\nsounds = ['short.wav']\nsize = 1\n");
    reentrant.host.files.add("short.wav", tone_wav(1000.0, 0.5, 64));
    rkau_context_desc desc = reentrant.host.context_desc();
    desc.diagnostics =
        rkau_diagnostic_callback{.user_data = &reentrant, .report = &ReentrantHost::report};
    desc.notifications =
        rkau_notification_callback{.user_data = &reentrant, .notify = &ReentrantHost::notify};
    REQUIRE(rkau_context_create(&desc, &reentrant.context) == RKAU_OK);
    // The warning of the event file calls the callback.
    REQUIRE(rkau_event_file_load(reentrant.context, "events.toml", 11) == RKAU_OK);
    // The warning of the mix file calls it too: a mix load from it gives an
    // error, and the outer load still works.
    REQUIRE(rkau_mix_load(reentrant.context, "mix.toml", 8) == RKAU_OK);
    CHECK((reentrant.results ==
           std::vector<rkau_result>{RKAU_ERROR_INVALID_ARGUMENT, RKAU_ERROR_INVALID_ARGUMENT,
                                    RKAU_OK, RKAU_OK, RKAU_ERROR_INVALID_ARGUMENT,
                                    RKAU_ERROR_INVALID_ARGUMENT, RKAU_OK, RKAU_OK}));
    rkau_bus_id music = 0;
    CHECK(rkau_bus_find(reentrant.context, "music", 5, &music) == RKAU_OK);
    reentrant.results.clear();
    rkau_event_id event = 0;
    REQUIRE(rkau_event_find(reentrant.context, "short", 5, &event) == RKAU_OK);
    REQUIRE(rkau_event_play(reentrant.context, event, nullptr) == RKAU_OK);
    rkau_context_update(reentrant.context, 0.0F);
    std::vector<float> output(std::size_t{256} * 2);
    rkau_context_render(reentrant.context, output.data(), 256);
    rkau_context_update(reentrant.context, 0.0F);
    CHECK((reentrant.results == std::vector<rkau_result>{RKAU_ERROR_INVALID_ARGUMENT, RKAU_OK}));
    rkau_context_destroy(reentrant.context);
    CHECK(reentrant.host.allocator.live_allocations() == 0);
}

namespace {

// A context with 2 voices, the bus "sfx", and the events "bg" (priority 0,
// a loop on master), "sfx" (on sfx, at most 1 instance, stop_oldest with a
// fade out of 1 s), "x" (priority 0 on sfx) and "y" (priority 0, -6 dB, on
// master) and "z" (priority 128).
struct VoiceLimitContext {
    TestHost host;
    rkau_context* context = nullptr;

    VoiceLimitContext() {
        host.files.add("tone.wav", tone_wav(1000.0, 0.5, 48000));
        host.files.add("mix.toml", "[bus.sfx]\n");
        host.files.add("events.toml",
                       "[events.bg]\nsounds = ['tone.wav']\npriority = 0\nloop = true\n"
                       "[events.sfx]\nsounds = ['tone.wav']\nbus = 'sfx'\nmax_instances = 1\n"
                       "at_limit = 'stop_oldest'\nfade_out = 1.0\n"
                       "[events.x]\nsounds = ['tone.wav']\npriority = 0\nbus = 'sfx'\n"
                       "[events.y]\nsounds = ['tone.wav']\npriority = 0\nvolume_db = -6\n"
                       "[events.z]\nsounds = ['tone.wav']\n");
        rkau_context_desc desc = host.context_desc();
        desc.max_voices = 2;
        if (rkau_context_create(&desc, &context) == RKAU_OK) {
            rkau_mix_load(context, "mix.toml", 8);
            rkau_event_file_load(context, "events.toml", 11);
        }
    }
    ~VoiceLimitContext() { rkau_context_destroy(context); }
    VoiceLimitContext(const VoiceLimitContext&) = delete;
    VoiceLimitContext& operator=(const VoiceLimitContext&) = delete;
    VoiceLimitContext(VoiceLimitContext&&) = delete;
    VoiceLimitContext& operator=(VoiceLimitContext&&) = delete;

    [[nodiscard]] rkau_instance play(std::string_view name) const {
        rkau_event_id event = 0;
        rkau_instance instance = 0;
        rkau_event_find(context, name.data(), name.size(), &event);
        rkau_event_play(context, event, &instance);
        return instance;
    }
    void pause_sfx() const {
        rkau_bus_id bus = 0;
        rkau_bus_find(context, "sfx", 3, &bus);
        rkau_bus_set_paused(context, bus, 1);
    }
    void step() const {
        std::vector<float> block(std::size_t{512} * 2);
        rkau_context_update(context, 0.0F);
        rkau_context_render(context, block.data(), 512);
    }
    [[nodiscard]] rkau_instance_state state(rkau_instance instance) const {
        rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
        rkau_instance_get_state(context, instance, &state);
        return state;
    }
};

} // namespace

TEST_CASE("mix limit victim on a paused bus gives its voice, and an audible voice plays on") {
    const VoiceLimitContext limits;
    const rkau_instance background = limits.play("bg");
    REQUIRE(background != 0);
    REQUIRE(limits.play("sfx") != 0);
    limits.step();
    limits.pause_sfx();
    limits.step();
    // No voice is free. The paused instance makes no sound, so its fade out
    // cannot play: it gives its voice, and "bg" keeps its own.
    REQUIRE(limits.play("sfx") != 0);
    limits.step();
    limits.step();
    CHECK(limits.state(background) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("mix voice steal takes the voice of a paused instance before an audible one") {
    const VoiceLimitContext limits;
    const rkau_instance paused = limits.play("x");
    const rkau_instance audible = limits.play("y");
    REQUIRE(paused != 0);
    REQUIRE(audible != 0);
    limits.step();
    limits.pause_sfx();
    limits.step();
    // "x" has the higher volume, but it is on a paused bus: it is silent.
    REQUIRE(limits.play("z") != 0);
    limits.step();
    limits.step();
    CHECK(limits.state(paused) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(limits.state(audible) == RKAU_INSTANCE_STATE_PLAYING);
}
