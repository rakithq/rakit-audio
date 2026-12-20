// Tests of the sends, the reverb and the ducking of a mix through the C API.
#include "global_new_counter.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "tone_measure.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::amplitude_at;
using rakit::test::butterworth_gain;
using rakit::test::count_differences;
using rakit::test::decibels;
using rakit::test::FilterShape;
using rakit::test::largest_step;
using rakit::test::make_wav;
using rakit::test::MixContext;
using rakit::test::sine_at;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

// One event for each sound of MixContext on the bus sfx, and click.wav.
constexpr std::string_view sfx_events = "[events.tone]\n"
                                        "sounds = ['tone.wav']\n"
                                        "bus = 'sfx'\n"
                                        "[events.high]\n"
                                        "sounds = ['high.wav']\n"
                                        "bus = 'sfx'\n"
                                        "[events.click]\n"
                                        "sounds = ['click.wav']\n"
                                        "bus = 'sfx'\n";

// Adds click.wav: one frame of `value`.
void add_click(MixContext& context, double value = 1.0) {
    context.host.files.add(
        "click.wav", rakit::test::make_wav(WavSpec{.encoding = WavEncoding::float32}, {value}));
}

// A context with `mix` and sfx_events, which plays `event` from the next
// frame.
void start(MixContext& context, std::string_view mix, std::string_view event) {
    add_click(context);
    REQUIRE(context.load_mix(mix) == RKAU_OK);
    REQUIRE(context.load_events(sfx_events) == RKAU_OK);
    CHECK(context.host.diagnostics.text().empty());
    REQUIRE(context.play(event) != 0);
    context.update();
}

// The sounds and events of the ducking tests: "music" plays 1 in each frame
// on the bus music, so that the output is the gain of the bus. "line" plays
// 0.3 s of silence on the bus dialog and "long_line" 5 s, "shout" 5 s of
// silence on the bus shouts, and "effect" 1 in each frame on the bus sfx.
void load_ducking(MixContext& context, std::string_view mix) {
    const WavSpec format{.encoding = WavEncoding::float32};
    context.host.files.add("one.wav", make_wav(format, std::vector<double>(480000, 1.0)));
    context.host.files.add("line.wav", make_wav(format, std::vector<double>(14400, 0.0)));
    context.host.files.add("long.wav", make_wav(format, std::vector<double>(240000, 0.0)));
    REQUIRE(context.load_mix(mix) == RKAU_OK);
    REQUIRE(context.load_events("[events.music]\nsounds = ['one.wav']\nbus = 'music'\n"
                                "[events.effect]\nsounds = ['one.wav']\nbus = 'sfx'\n"
                                "[events.line]\nsounds = ['line.wav']\nbus = 'dialog'\n"
                                "[events.long_line]\nsounds = ['long.wav']\nbus = 'dialog'\n"
                                "fade_out = 1.0\n"
                                "[events.shout]\nsounds = ['long.wav']\nbus = 'shouts'\n") ==
            RKAU_OK);
    CHECK(context.host.diagnostics.text().empty());
}

constexpr std::string_view ducking_buses = "[bus.music]\n[bus.sfx]\n[bus.dialog]\n"
                                           "[bus.shouts]\nparent = 'dialog'\n";

// The level in dB of the last frame of each of `count` game frames of 10 ms:
// an update, then 480 output frames.
std::vector<double> levels_after(const MixContext& context, std::size_t count) {
    std::vector<double> levels;
    for (std::size_t step = 0; step < count; ++step) {
        context.update(0.01F);
        levels.push_back(decibels(static_cast<double>(context.render_left(480).back())));
    }
    return levels;
}

// Plays the event `count` times.
std::vector<rkau_instance> play_many(const MixContext& context, std::string_view event,
                                     std::size_t count) {
    std::vector<rkau_instance> instances;
    for (std::size_t index = 0; index < count; ++index) {
        instances.push_back(context.play(event));
        CHECK(instances.back() != 0);
    }
    return instances;
}

// The number of levels that are not near `expected(index)`.
template <class Expected>
std::size_t count_wrong(const std::vector<double>& levels, const Expected& expected,
                        double tolerance = 0.01) {
    std::size_t wrong = 0;
    for (std::size_t index = 0; index < levels.size(); ++index) {
        if (std::abs(levels[index] - expected(static_cast<double>(index))) > tolerance) {
            ++wrong;
        }
    }
    return wrong;
}

double rms(const std::vector<float>& samples, std::size_t first, std::size_t count) {
    double sum = 0.0;
    for (std::size_t index = first; index < first + count; ++index) {
        sum += static_cast<double>(samples[index]) * static_cast<double>(samples[index]);
    }
    return std::sqrt(sum / static_cast<double>(count));
}

// The largest size of the samples of one channel of interleaved frames.
float peak_of(const std::vector<float>& frames, std::uint32_t channel, std::uint32_t stride) {
    float peak = 0.0F;
    for (std::size_t index = channel; index < frames.size(); index += stride) {
        peak = std::max(peak, std::abs(frames[index]));
    }
    return peak;
}

} // namespace

TEST_CASE("mix send: a sine sent at -12 dB reaches the target bus at -12 dB") {
    MixContext context;
    // The hall has no reverb here, so that the sine stays a sine: the output
    // is the sine of sfx and the one of the hall.
    start(context, "[bus.sfx.sends]\nhall = -12\n[bus.hall]\n", "tone");
    const std::vector<float> left = context.render_left(4800);
    std::vector<float> expected(4800);
    for (std::size_t frame = 0; frame < expected.size(); ++frame) {
        expected[frame] = static_cast<float>(static_cast<double>(sine_at(1000.0, 0.5, frame)) *
                                             (1.0 + 0.2511886432));
    }
    CHECK(count_differences(left, expected, 1e-6F) == 0);
}

TEST_CASE("mix send takes the sound after the filters and the volume of its bus") {
    MixContext context;
    start(context,
          "[bus.sfx]\nvolume_db = -6\nlow_pass_hz = 4000\n"
          "[bus.sfx.sends]\nhall = -6\n"
          "[bus.hall]\n",
          "high");
    const std::vector<float> left = context.render_left(9600);
    const std::vector<float> steady(left.begin() + 4800, left.end());
    const double gain = butterworth_gain(FilterShape::low_pass, 4000.0, 4000.0, 48000.0);
    const double expected = 0.5 * gain * 0.5011872336 * (1.0 + 0.5011872336);
    CHECK(std::abs(amplitude_at(steady, 4000.0, 4800) - expected) < 1e-4);
}

TEST_CASE("mix send goes through the filter, the volume and the parents of its target") {
    MixContext context;
    start(context,
          "[bus.sfx.sends]\nhall = 0\n"
          "[bus.world]\nvolume_db = -6\n"
          "[bus.hall]\nparent = 'world'\nvolume_db = -6\nlow_pass_hz = 4000\n",
          "high");
    const std::vector<float> left = context.render_left(9600);
    const std::vector<float> steady(left.begin() + 4800, left.end());
    // The low-pass filter moves its sound by a quarter turn at its cutoff,
    // so the two parts add like the sides of a right triangle.
    const double gain = butterworth_gain(FilterShape::low_pass, 4000.0, 4000.0, 48000.0);
    const double sent = gain * 0.5011872336 * 0.5011872336;
    CHECK(std::abs(amplitude_at(steady, 4000.0, 4800) - (0.5 * std::hypot(1.0, sent))) < 1e-4);
}

TEST_CASE("mix sends reach several buses, and a chain of sends works in each file order") {
    // sfx sends to a and c, and a to c: master gets 1 + 1/2 + 1/2 + 1/4.
    const std::vector<std::string> parts = {
        "[bus.sfx.sends]\na = -6.0205999133\nc = -6.0205999133\n",
        "[bus.a.sends]\nc = -6.0205999133\n",
        "[bus.c]\n",
    };
    std::vector<std::size_t> order = {0, 1, 2};
    do {
        MixContext context;
        start(context, parts[order[0]] + parts[order[1]] + parts[order[2]], "tone");
        const std::vector<float> left = context.render_left(1000);
        std::vector<float> expected(1000);
        for (std::size_t frame = 0; frame < expected.size(); ++frame) {
            expected[frame] = sine_at(1000.0, 0.5, frame) * 2.25F;
        }
        CHECK(count_differences(left, expected, 1e-6F) == 0);
    } while (std::ranges::next_permutation(order).found);
}

TEST_CASE("mix send to a parent bus adds to the sound that goes there anyway") {
    MixContext context;
    start(context,
          "[bus.world]\nvolume_db = -6.0205999133\n"
          "[bus.sfx]\nparent = 'world'\n"
          "[bus.sfx.sends]\nworld = 0\nmaster = 0\n",
          "tone");
    const std::vector<float> left = context.render_left(1000);
    std::vector<float> expected(1000);
    for (std::size_t frame = 0; frame < expected.size(); ++frame) {
        expected[frame] = sine_at(1000.0, 0.5, frame) * 2.0F;
    }
    CHECK(count_differences(left, expected, 1e-6F) == 0);
}

TEST_CASE("mix pause of a bus stops its sends, and the tail of the reverb plays on") {
    MixContext context;
    start(context,
          "[bus.sfx.sends]\nhall = 0\n"
          "[bus.hall.reverb]\ndecay_seconds = 1\npre_delay_ms = 0\n",
          "tone");
    context.skip(24000);
    for (const std::string_view name : {"sfx", "hall"}) {
        REQUIRE(rkau_bus_set_paused(context.get(), context.bus(name), 1) == RKAU_OK);
    }
    context.update();
    const std::vector<float> left = context.render_left(48000);
    // 60 dB for each second, from 0.1 s after the pause.
    const double early = rms(left, 4800, 4800);
    const double late = rms(left, 28800, 4800);
    CHECK(early > 0.01);
    CHECK(std::abs(decibels(late / early) + 30.0) < 5.0);
}

TEST_CASE("mix reverb bus plays only the echoes, after its pre-delay") {
    MixContext context;
    // The click plays on the bus with the reverb itself.
    start(context, "[bus.sfx.reverb]\npre_delay_ms = 100\nroom_size = 0\n", "click");
    const std::vector<float> left = context.render_left(48000);
    // The smallest room has its first echo after about 7 ms.
    const std::vector<float> before(left.begin(), left.begin() + 5000);
    CHECK(peak_of(before, 0, 1) == 0.0F);
    const std::vector<float> after(left.begin() + 5000, left.begin() + 7200);
    CHECK(peak_of(after, 0, 1) > 0.001F);
}

TEST_CASE("mix reverb settings reach the reverb: decay, room size and damping") {
    // The level of the tail of a click 0.5 s after its level at 0.2 s, for
    // two settings.
    const auto fall = [](std::string_view settings, double frequency) {
        MixContext context;
        start(context, "[bus.sfx.reverb]\n" + std::string(settings), "click");
        const std::vector<float> left = context.render_left(48000);
        const auto level = [&](std::size_t first) {
            // The part of the tail near the frequency, in pieces of 10 ms.
            double energy = 0.0;
            for (std::size_t piece = 0; piece < 10; ++piece) {
                const auto begin =
                    left.begin() + static_cast<std::ptrdiff_t>(first + (piece * 480));
                const std::vector<float> part(begin, begin + 480);
                const double amplitude = amplitude_at(part, frequency, 0);
                energy += amplitude * amplitude;
            }
            return std::sqrt(energy);
        };
        return decibels(level(33600) / level(9600));
    };
    const double normal = fall("decay_seconds = 1\ndamping = 0\n", 5000.0);
    CHECK(std::abs(normal + 30.0) < 6.0);
    CHECK(fall("decay_seconds = 4\ndamping = 0\n", 5000.0) > -14.0);
    CHECK(fall("decay_seconds = 1\ndamping = 0.5\n", 5000.0) < normal - 12.0);
    const auto first_echo = [](std::string_view settings) {
        MixContext context;
        start(context, "[bus.sfx.reverb]\npre_delay_ms = 0\n" + std::string(settings), "click");
        const std::vector<float> left = context.render_left(9600);
        return std::ranges::find_if(left, [](float value) { return value != 0.0F; }) - left.begin();
    };
    CHECK(first_echo("room_size = 0\n") < 480);
    CHECK(first_echo("room_size = 1\n") > 2400);
}

TEST_CASE("mix reverb applies the filters before it and the volume after it") {
    const auto render = [](std::string_view keys) {
        MixContext context;
        start(context, "[bus.sfx]\n" + std::string(keys) + "[bus.sfx.reverb]\n", "tone");
        return context.render_left(24000);
    };
    const std::vector<float> full = render("");
    std::vector<float> expected = render("volume_db = -6.0205999133\n");
    for (float& sample : expected) {
        sample *= 2.0F;
    }
    CHECK(peak_of(full, 0, 1) > 0.1F);
    CHECK(count_differences(full, expected, 1e-6F) == 0);
    const std::vector<float> low = render("low_pass_hz = 100\n");
    CHECK(rms(low, 12000, 12000) < rms(full, 12000, 12000) * 0.02);
}

TEST_CASE("mix reverb of a 5.1 and a 7.1 output plays on all channels but center and low") {
    for (const std::uint32_t channels : {6U, 8U}) {
        MixContext context(channels);
        start(context, "[bus.sfx.reverb]\n", "click");
        const std::vector<float> output = context.render(24000);
        for (std::uint32_t channel = 0; channel < channels; ++channel) {
            const bool silent = channel == 2 || channel == 3;
            CHECK((peak_of(output, channel, channels) == 0.0F) == silent);
        }
    }
}

TEST_CASE("mix reverb tail ends in exact silence, and a later sound plays again") {
    MixContext context;
    start(context, "[bus.sfx.sends]\nhall = 0\n[bus.hall.reverb]\ndecay_seconds = 0.2\n", "click");
    const std::vector<float> first = context.render_left(48000);
    CHECK(peak_of(first, 0, 1) == 1.0F);
    CHECK(rms(first, 2400, 4800) > 0.0);
    const std::vector<float> silence = context.render_left(4800);
    CHECK(peak_of(silence, 0, 1) == 0.0F);
    REQUIRE(context.play("click") != 0);
    context.update();
    CHECK(count_differences(context.render_left(48000), first, 1e-6F) == 0);
}

TEST_CASE("mix reverbs of two buses do not change each other") {
    const auto render = [](std::string_view mix) {
        MixContext context;
        start(context, mix, "click");
        // Without the click itself.
        context.skip(1);
        return context.render_left(24000);
    };
    const std::vector<float> both =
        render("[bus.sfx.sends]\nhall = 0\ncave = 0\n"
               "[bus.hall.reverb]\nroom_size = 1\n[bus.cave.reverb]\nroom_size = 0\n");
    const std::vector<float> hall =
        render("[bus.sfx.sends]\nhall = 0\n[bus.hall.reverb]\nroom_size = 1\n");
    std::vector<float> sum =
        render("[bus.sfx.sends]\ncave = 0\n[bus.cave.reverb]\nroom_size = 0\n");
    for (std::size_t frame = 0; frame < sum.size(); ++frame) {
        sum[frame] += hall[frame];
    }
    CHECK(peak_of(hall, 0, 1) > 0.01F);
    CHECK(count_differences(both, sum, 1e-5F) == 0);
}

TEST_CASE("mix reverb memory has the mix tag and goes back to the host at destroy") {
    rakit::test::TestHost host;
    host.files.add("mix.toml", "[bus.sfx.sends]\nhall = -6\ncave = -9\n"
                               "[bus.hall.reverb]\n[bus.cave.reverb]\ndecay_seconds = 5\n");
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

TEST_CASE("mix load with reverbs, sends and ducking out of memory at each allocation leaks "
          "nothing") {
    constexpr std::string_view mix = "[bus.sfx.sends]\nhall = -6\ncave = -9\n"
                                     "[bus.hall.reverb]\n[bus.cave.reverb]\n[bus.music]\n"
                                     "[[ducking]]\nwhen = 'sfx'\ntarget = 'music'\n"
                                     "amount_db = 6\n";
    for (std::size_t allowed = 0;; ++allowed) {
        MixContext context;
        context.host.files.add("mix.toml", std::string(mix));
        const std::size_t live_before = context.host.allocator.live_allocations();
        context.host.allocator.fail_after(allowed);
        const rkau_result result = rkau_mix_load(context.get(), "mix.toml", 8);
        context.host.allocator.fail_after(1000000);
        if (result == RKAU_OK) {
            // The two reverbs and their memory, the sends and the names are
            // some of the allocations.
            CHECK(allowed > 10);
            break;
        }
        CHECK(result == RKAU_ERROR_OUT_OF_MEMORY);
        CHECK(context.host.allocator.live_allocations() == live_before);
        CHECK(rkau_mix_load(context.get(), "mix.toml", 8) == RKAU_OK);
    }
}

TEST_CASE("mix render with sends and an active reverb allocates nothing") {
    MixContext context;
    start(context, "[bus.sfx.sends]\nhall = -6\n[bus.hall.reverb]\n", "tone");
    std::vector<float> output(std::size_t{512} * 2);
    const std::size_t host_before = context.host.allocator.total_allocations();
    const std::size_t new_before = rakit::test::global_new_calls();
    // The tone and the first part of the tail after it.
    for (int call = 0; call < 120; ++call) {
        rkau_context_render(context.get(), output.data(), 512);
    }
    CHECK(context.host.allocator.total_allocations() == host_before);
    CHECK(rakit::test::global_new_calls() == new_before);
    CHECK(peak_of(output, 0, 2) > 0.0F);
}

TEST_CASE("mix ducking follows the attack, the amount and the release over time") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\namount_db = 12\n"
                              "attack_ms = 100\nrelease_ms = 400\n");
    REQUIRE(context.play("music") != 0);
    CHECK(count_wrong(levels_after(context, 5), [](double) { return 0.0; }) == 0);
    REQUIRE(context.play("line") != 0);
    // The line plays in 30 game frames. The level falls by 1.2 dB in each of
    // the first 10, and stays.
    CHECK(count_wrong(levels_after(context, 30),
                      [](double index) { return std::max(-1.2 * (index + 1.0), -12.0); }) == 0);
    // It ended: the level rises by 0.3 dB in each of 40 frames.
    CHECK(count_wrong(levels_after(context, 50), [](double index) {
              return std::min(-12.0 + (0.3 * (index + 1.0)), 0.0);
          }) == 0);
    // Back at the exact volume.
    CHECK(context.render_left(480) == std::vector<float>(480, 1.0F));
}

TEST_CASE("mix ducking has an attack of 100 ms and a release of 500 ms when the rule gives none") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 10\n");
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("line") != 0);
    CHECK(count_wrong(levels_after(context, 30),
                      [](double index) { return std::max(-(index + 1.0), -10.0); }) == 0);
    CHECK(count_wrong(levels_after(context, 50),
                      [](double index) { return -10.0 + (0.2 * (index + 1.0)); }) == 0);
}

TEST_CASE("mix ducking moves in a smooth line inside each game frame") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 100\n"
                              // A rule that does not play changes nothing.
                              "[[ducking]]\nwhen = 'sfx'\ntarget = 'music'\n"
                              "amount_db = 30\n");
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("long_line") != 0);
    std::vector<float> all;
    for (int frame = 0; frame < 10; ++frame) {
        context.update(0.02F);
        const std::vector<float> part = context.render_left(960);
        all.insert(all.end(), part.begin(), part.end());
    }
    // From 1 to 0.1 in 4800 frames, the fastest part falls by 4 dB in 960
    // frames: 0.000385 for each frame.
    CHECK(largest_step(all) < 0.0004F);
    CHECK(std::abs(decibels(static_cast<double>(all.back())) + 20.0) < 0.001);
}

TEST_CASE("mix ducking moves by 100 ms at most in a long update") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 12\nattack_ms = 100\nrelease_ms = 500\n");
    REQUIRE(context.play("music") != 0);
    const rkau_instance line = context.play("long_line");
    static_cast<void>(levels_after(context, 20));
    REQUIRE(rkau_instance_stop(context.get(), line, 0.0F) == RKAU_OK);
    context.update(1.0F);
    const std::vector<float> ramp = context.render_left(4800);
    // 12 dB in 500 ms are 2.4 dB in 100 ms, with a ramp over all of them.
    CHECK(std::abs(decibels(static_cast<double>(ramp[479])) + 11.72) < 0.02);
    CHECK(std::abs(decibels(static_cast<double>(ramp.back())) + 9.6) < 0.001);

    // So a line that starts right after a long update finds the music quiet.
    context.update(1.0F);
    context.skip(480);
    REQUIRE(context.play("long_line") != 0);
    CHECK(levels_after(context, 1).back() < -8.0);
}

TEST_CASE("mix ducking keeps its level when a pause comes with no game time") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 100\n");
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("long_line") != 0);
    context.update(0.033F);
    context.skip(1584);
    context.update(0.033F);
    const double before = decibels(static_cast<double>(context.render_left(1584).back()));
    CHECK(std::abs(before + 13.2) < 0.001);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("dialog"), 1) == RKAU_OK);
    context.update(0.0F);
    CHECK(std::abs(decibels(static_cast<double>(context.render_left(1584).back())) - before) <
          0.001);
}

TEST_CASE("mix ducking falls as fast as the rule that sets the volume") {
    // The slow rule goes back while the fast one starts.
    for (const bool fast_first : {true, false}) {
        const std::string fast = "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                                 "amount_db = 20\nattack_ms = 5\n";
        const std::string slow = "[[ducking]]\nwhen = 'sfx'\ntarget = 'music'\n"
                                 "amount_db = 1\nrelease_ms = 10000\n";
        MixContext context;
        load_ducking(context,
                     std::string(ducking_buses) + (fast_first ? fast + slow : slow + fast));
        REQUIRE(context.load_events("[events.hum]\nsounds = ['long.wav']\nbus = 'sfx'\n",
                                    "hum.toml") == RKAU_OK);
        REQUIRE(context.play("music") != 0);
        const rkau_instance hum = context.play("hum");
        static_cast<void>(levels_after(context, 20));
        REQUIRE(rkau_instance_stop(context.get(), hum, 0.0F) == RKAU_OK);
        REQUIRE(context.play("long_line") != 0);
        context.update(0.05F);
        CHECK(std::abs(decibels(static_cast<double>(context.render_left(480).back())) + 20.0) <
              0.001);
    }
}

TEST_CASE("mix ducking falls as fast as the faster of two rules with one amount") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 50\n"
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 5\n");
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("long_line") != 0);
    context.update(0.05F);
    CHECK(std::abs(decibels(static_cast<double>(context.render_left(480).back())) + 20.0) < 0.001);
}

TEST_CASE("mix ducking rises as slowly as the slowest rule of the target") {
    // The fast rule ends in this update, and the slow one holds the volume.
    for (const bool fast_first : {true, false}) {
        const std::string fast = "[[ducking]]\nwhen = 'shouts'\ntarget = 'music'\n"
                                 "amount_db = 18\nattack_ms = 5\nrelease_ms = 5\n";
        const std::string slow = "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                                 "amount_db = 12\nattack_ms = 5\nrelease_ms = 100\n";
        MixContext context;
        load_ducking(context,
                     std::string(ducking_buses) + (fast_first ? fast + slow : slow + fast));
        REQUIRE(context.play("music") != 0);
        const rkau_instance shout = context.play("shout");
        static_cast<void>(levels_after(context, 5));
        REQUIRE(rkau_instance_stop(context.get(), shout, 0.0F) == RKAU_OK);
        context.update(0.1F);
        const std::vector<float> ramp = context.render_left(4800);
        CHECK(decibels(static_cast<double>(ramp[479])) < -12.0);
        CHECK(std::abs(decibels(static_cast<double>(ramp.back()))) < 0.001);
    }
}

TEST_CASE("mix ducking ends when the sound stops, also while it fades out") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 12\nattack_ms = 100\nrelease_ms = 400\n");
    REQUIRE(context.play("music") != 0);
    const rkau_instance line = context.play("long_line");
    REQUIRE(line != 0);
    static_cast<void>(levels_after(context, 20));
    // The event has a fade out of 1 s.
    REQUIRE(rkau_instance_stop(context.get(), line, RKAU_FADE_EVENT) == RKAU_OK);
    CHECK(count_wrong(levels_after(context, 40),
                      [](double index) { return -12.0 + (0.3 * (index + 1.0)); }) == 0);
}

TEST_CASE("mix ducking ends for a paused bus, and starts again at the resume from its level") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 12\nattack_ms = 100\nrelease_ms = 400\n");
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("long_line") != 0);
    static_cast<void>(levels_after(context, 20));
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("dialog"), 1) == RKAU_OK);
    CHECK(count_wrong(levels_after(context, 20),
                      [](double index) { return -12.0 + (0.3 * (index + 1.0)); }) == 0);
    REQUIRE(rkau_bus_set_paused(context.get(), context.bus("dialog"), 0) == RKAU_OK);
    CHECK(count_wrong(levels_after(context, 10), [](double index) {
              return std::max(-6.0 - (1.2 * (index + 1.0)), -12.0);
          }) == 0);
}

TEST_CASE("mix ducking counts a sound on a bus below, and ducks the buses below its target") {
    MixContext context;
    load_ducking(context, "[bus.quiet]\n[bus.music]\nparent = 'quiet'\n[bus.sfx]\n[bus.dialog]\n"
                          "[bus.shouts]\nparent = 'dialog'\n"
                          "[[ducking]]\nwhen = 'dialog'\ntarget = 'quiet'\n"
                          "amount_db = 12\nattack_ms = 100\n");
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("shout") != 0);
    const std::vector<double> levels = levels_after(context, 20);
    CHECK(std::abs(levels[4] + 6.0) < 0.01);
    CHECK(std::abs(levels.back() + 12.0) < 0.01);
}

TEST_CASE("mix ducking changes no other bus, and a sound on another bus does not start it") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'shouts'\ntarget = 'music'\n"
                              "amount_db = 12\n");
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("long_line") != 0);
    CHECK(count_wrong(levels_after(context, 20), [](double) { return 0.0; }) == 0);
    REQUIRE(context.play("shout") != 0);
    REQUIRE(context.play("effect") != 0);
    // The music at -12 dB and the effect at 0 dB.
    CHECK(std::abs(levels_after(context, 20).back() - decibels(1.0 + 0.2511886432)) < 0.001);
}

TEST_CASE("mix ducking uses the largest amount of the rules with the same target") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 6\nattack_ms = 100\nrelease_ms = 100\n"
                              "[[ducking]]\nwhen = 'sfx'\ntarget = 'music'\n"
                              "amount_db = 12\nattack_ms = 100\nrelease_ms = 100\n"
                              "[[ducking]]\nwhen = 'shouts'\ntarget = 'sfx'\n"
                              "amount_db = 75\nattack_ms = 0\n");
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("shout") != 0);
    static_cast<void>(levels_after(context, 20));
    CHECK(std::abs(levels_after(context, 1).back() + 6.0) < 0.01);
    const rkau_instance effect = context.play("effect");
    REQUIRE(effect != 0);
    // The rule of sfx passes the other one after half of its attack. The
    // effect itself is at -75 dB, just loud enough to be a real voice.
    CHECK(count_wrong(levels_after(context, 15), [](double index) {
              return -std::clamp(1.2 * (index + 1.0), 6.0, 12.0);
          }) == 0);
    REQUIRE(rkau_instance_stop(context.get(), effect, 0.0F) == RKAU_OK);
    CHECK(count_wrong(levels_after(context, 15), [](double index) {
              return -std::clamp(12.0 - (1.2 * (index + 1.0)), 6.0, 12.0);
          }) == 0);
}

TEST_CASE("mix ducking with an attack and a release of 0 jumps over 5 ms, also with no game time") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 0\nrelease_ms = 0\n");
    REQUIRE(context.play("music") != 0);
    const rkau_instance line = context.play("long_line");
    REQUIRE(line != 0);
    context.update();
    const std::vector<float> down = context.render_left(480);
    CHECK(largest_step(down) < 0.0038F);
    CHECK(down[200] > 0.12F);
    CHECK(std::abs(down[240] - 0.1F) < 1e-6F);
    REQUIRE(rkau_instance_stop(context.get(), line, 0.0F) == RKAU_OK);
    context.update();
    const std::vector<float> rise = context.render_left(480);
    CHECK(largest_step(rise) < 0.0038F);
    CHECK(rise[240] == 1.0F);
}

TEST_CASE("mix ducking moves on while its target is silent") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 100\n");
    REQUIRE(context.play("long_line") != 0);
    for (int frame = 0; frame < 20; ++frame) {
        context.update(0.01F);
        context.skip(480);
    }
    // The music starts at the level of the ducking, with no ramp from 1.
    REQUIRE(context.play("music") != 0);
    context.update(0.01F);
    CHECK(std::abs(context.render_left(480).front() - 0.1F) < 1e-6F);
}

TEST_CASE("mix ducking waits while no game time passes, and a long update ends the attack") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 100\n");
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("long_line") != 0);
    for (int call = 0; call < 5; ++call) {
        context.update();
        CHECK(context.render_left(480) == std::vector<float>(480, 1.0F));
    }
    // One update of 1 s: the attack still takes 100 ms of sound.
    context.update(1.0F);
    const std::vector<float> left = context.render_left(9600);
    CHECK(left[2400] > 0.5F);
    CHECK(left[4700] > 0.1001F);
    CHECK(std::abs(left[4800] - 0.1F) < 1e-6F);
    CHECK(largest_step(left) < 0.0002F);
}

TEST_CASE("mix ducking ends an attack of 4 s without a step") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 4000\n");
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("long_line") != 0);
    std::vector<float> left;
    for (int call = 0; call < 40; ++call) {
        context.update(0.1F);
        const std::vector<float> part = context.render_left(4800);
        left.insert(left.end(), part.begin(), part.end());
    }
    // The volume falls by 5.6% in 4800 frames: 0.0000117 for each frame.
    CHECK(largest_step(left) < 0.000013F);
    CHECK(std::abs(left.back() - 0.1F) < 1e-6F);
}

TEST_CASE("mix ducking lowers the sends of its target too, on top of the volume") {
    MixContext context;
    load_ducking(context, "[bus.music]\nvolume_db = -6.0205999133\n[bus.music.sends]\nhall = 0\n"
                          "[bus.hall]\n[bus.sfx]\n[bus.dialog]\n[bus.shouts]\n"
                          "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\namount_db = 12\n");
    REQUIRE(context.play("music") != 0);
    context.update();
    CHECK(std::abs(context.render_left(480).back() - 1.0F) < 1e-6F);
    REQUIRE(context.play("long_line") != 0);
    CHECK(std::abs(levels_after(context, 20).back() + 12.0) < 0.001);
}

TEST_CASE("mix ducking does not count an event with no sound") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 0\n");
    REQUIRE(context.load_events("[events.mute]\nsounds = ['gone.wav']\nbus = 'dialog'\n",
                                "mute.toml") == RKAU_OK);
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("mute") != 0);
    context.update(0.1F);
    CHECK(context.render_left(960) == std::vector<float>(960, 1.0F));
}

TEST_CASE("mix ducking starts when a stream starts to play, not while it waits for its blocks") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 0\n");
    context.host.streams.add("speech.wav", make_wav(WavSpec{.encoding = WavEncoding::float32},
                                                    std::vector<double>(240000, 0.0)));
    context.host.streams.set_mode(rakit::test::MemoryStreams::Mode::deferred);
    REQUIRE(context.load_events("[events.speech]\nsounds = ['speech.wav']\nload = 'stream'\n"
                                "bus = 'dialog'\n",
                                "speech.toml") == RKAU_OK);
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("speech") != 0);
    CHECK(count_wrong(levels_after(context, 10), [](double) { return 0.0; }) == 0);
    for (int round = 0; round < 20; ++round) {
        static_cast<void>(context.host.streams.complete_reads());
        static_cast<void>(levels_after(context, 1));
    }
    CHECK(std::abs(levels_after(context, 1).back() + 20.0) < 0.001);
}

TEST_CASE("mix ducking waits for a place in a full command queue") {
    // One command for each update.
    MixContext context(2, 1);
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 0\n"
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'sfx'\n"
                              "amount_db = 20\nattack_ms = 0\n");
    for (const std::string_view event : {"music", "effect", "long_line"}) {
        REQUIRE(context.play(event) != 0);
    }
    // The mix, three starts and two changes of the ducking.
    float last = 0.0F;
    for (int call = 0; call < 8; ++call) {
        context.update();
        last = context.render_left(480).back();
    }
    CHECK(std::abs(last - 0.2F) < 1e-6F);
}

TEST_CASE("mix ducking moves each target when the queue has room for one change") {
    MixContext context(2, 1);
    load_ducking(context, std::string(ducking_buses) +
                              "[bus.wind]\n"
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'sfx'\n"
                              "amount_db = 20\nattack_ms = 500\n"
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'wind'\n"
                              "amount_db = 20\nattack_ms = 500\n"
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 500\n");
    REQUIRE(context.play("music") != 0);
    static_cast<void>(levels_after(context, 5));
    REQUIRE(context.play("long_line") != 0);
    const std::vector<double> levels = levels_after(context, 60);
    // Half of the attack gives half of the 20 dB, some updates late.
    CHECK(std::abs(levels[25] + 10.0) < 2.5);
    CHECK(std::abs(levels.back() + 20.0) < 0.001);
}

TEST_CASE("mix ducking keeps its ramp while it waits for a place in the queue") {
    MixContext context(2, 1);
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 12\nattack_ms = 100\n");
    REQUIRE(context.play("music") != 0);
    static_cast<void>(levels_after(context, 5));
    REQUIRE(context.play("long_line") != 0);
    // The start takes the place, so the ducking waits over two updates.
    context.update(0.1F);
    context.update(0.001F);
    context.skip(48);
    context.update(0.001F);
    CHECK(decibels(static_cast<double>(context.render_left(480).back())) > -2.0);
}

TEST_CASE("mix ducking that fills the queue does not hold back the start of a sound") {
    MixContext context(2, 1);
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'sfx'\n"
                              "amount_db = 20\nattack_ms = 1000\n"
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 1000\n");
    REQUIRE(context.play("long_line") != 0);
    static_cast<void>(levels_after(context, 20));
    REQUIRE(context.play("music") != 0);
    CHECK(levels_after(context, 3).back() > -10.0);
}

TEST_CASE("mix ducking moves while the changes of other sounds fill the queue") {
    constexpr std::uint32_t sounds = 4;
    MixContext context(2, sounds);
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 20\nattack_ms = 500\n");
    REQUIRE(context.load_events("[events.hum]\nsounds = ['long.wav']\nloop = true\nbus = 'sfx'\n"
                                "params.fade = { range = [0, 1], smoothing = 2 }\n"
                                "[[events.hum.curves]]\nparam = 'fade'\ntarget = 'volume_db'\n"
                                "points = [[0, 0], [1, -20]]\n",
                                "hum.toml") == RKAU_OK);
    REQUIRE(context.play("music") != 0);
    const std::vector<rkau_instance> hums = play_many(context, "hum", sounds);
    static_cast<void>(levels_after(context, 5));
    REQUIRE(context.play("long_line") != 0);
    static_cast<void>(levels_after(context, 1));
    rkau_param_id fade = 0;
    REQUIRE(rkau_param_find(context.get(), "fade", 4, &fade) == RKAU_OK);
    for (const rkau_instance hum : hums) {
        REQUIRE(rkau_instance_set_param(context.get(), hum, fade, 1.0F) == RKAU_OK);
    }
    const std::vector<double> levels = levels_after(context, 60);
    CHECK(std::abs(levels[25] + 10.0) < 2.5);
    CHECK(std::abs(levels.back() + 20.0) < 0.001);
}

TEST_CASE("mix ducking update and render allocate nothing") {
    MixContext context;
    load_ducking(context, std::string(ducking_buses) +
                              "[[ducking]]\nwhen = 'dialog'\ntarget = 'music'\n"
                              "amount_db = 12\n");
    REQUIRE(context.play("music") != 0);
    REQUIRE(context.play("line") != 0);
    context.update();
    std::vector<float> output(std::size_t{480} * 2);
    const std::size_t host_before = context.host.allocator.total_allocations();
    const std::size_t new_before = rakit::test::global_new_calls();
    for (int call = 0; call < 100; ++call) {
        context.update(0.01F);
        rkau_context_render(context.get(), output.data(), 480);
    }
    CHECK(context.host.allocator.total_allocations() == host_before);
    CHECK(rakit::test::global_new_calls() == new_before);
}
