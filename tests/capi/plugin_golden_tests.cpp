// Golden tests of the example plug-ins of docs/plugins.md through the C API.
#include "example_plugins.h"
#include "golden_wav.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::matches_golden_wav;
using rakit::test::MixContext;
using rakit::test::WavAudio;

namespace {

std::string fixture(std::string_view name) {
    const std::optional<std::string> bytes =
        rakit::test::read_file_bytes(std::string(RAKIT_AUDIO_GOLDEN_DIR) + "/" + std::string(name));
    return bytes ? *bytes : std::string();
}

// Plays the 440 Hz tone of the goldens on the bus "sfx" of `mix`.
void play_tone(MixContext& context, std::string_view mix) {
    context.host.files.add("tone16.wav", fixture("input_tone_16bit_mono.wav"));
    REQUIRE(example_bit_crusher_register(context.get()) == RKAU_OK);
    REQUIRE(context.load_mix(mix) == RKAU_OK);
    REQUIRE(context.load_events("[events.tone]\nsounds = ['tone16.wav']\nbus = 'sfx'\n") ==
            RKAU_OK);
    CHECK(context.host.diagnostics.text().empty());
    REQUIRE(context.play("tone") != 0);
    context.update();
}

// The next 14,400 frames of the output.
WavAudio render(const MixContext& context) {
    return WavAudio{
        .sample_rate = rakit::test::default_sample_rate,
        .channel_count = 2,
        .samples = context.render(14400),
    };
}

} // namespace

TEST_CASE("the example bit-crusher on a bus changes the tone as the golden file shows") {
    MixContext context;
    play_tone(context, "[bus.sfx]\n[[bus.sfx.effects]]\n"
                       "type = 'bit_crusher'\nbits = 4\ndownsample = 6\n");
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "plugin_bit_crusher_tone_stereo",
                             render(context)));
}

TEST_CASE("the tone without the example bit-crusher is the plain tone") {
    MixContext context;
    play_tone(context, "[bus.sfx]\n");
    CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "event_tone_stereo", render(context)));
}

TEST_CASE("the example raw PCM decoder plays the tone through an event in each load mode") {
    MixContext context;
    const std::string bytes = fixture("input_tone_16bit_mono.pcm");
    context.host.files.add("tone.pcm", bytes);
    context.host.streams.add("tone.pcm", bytes);
    REQUIRE(example_raw_pcm_register(context.get()) == RKAU_OK);
    REQUIRE(context.load_events("[events.compressed]\nsounds = ['tone.pcm']\n"
                                "[events.decoded]\nsounds = ['tone.pcm']\nload = 'decoded'\n"
                                "[events.stream]\nsounds = ['tone.pcm']\nload = 'stream'\n") ==
            RKAU_OK);
    CHECK(context.host.diagnostics.text().empty());
    for (const std::string_view event : {"compressed", "decoded", "stream"}) {
        REQUIRE(context.play(event) != 0);
        context.update();
        CHECK(matches_golden_wav(RAKIT_AUDIO_GOLDEN_DIR, "event_tone_stereo", render(context)));
    }
}
