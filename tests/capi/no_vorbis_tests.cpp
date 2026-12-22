// The tests of a build with RAKIT_AUDIO_VORBIS=OFF, which has no Ogg Vorbis
// decoder: an Ogg Vorbis file is a file of no known format. Only that build
// compiles this file (tests/CMakeLists.txt).
#include "golden_audio.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::TestContext;
using rakit::test::TestHost;

namespace {

void update(rkau_context* context) {
    CHECK(rkau_context_update(context, 0.0F) == RKAU_OK);
}

rkau_instance play(rkau_context* context, std::string_view event) {
    rkau_event_id event_id = 0;
    CHECK(rkau_event_find(context, event.data(), event.size(), &event_id) == RKAU_OK);
    rkau_instance instance = 0;
    CHECK(rkau_event_play(context, event_id, &instance) == RKAU_OK);
    return instance;
}

float peak(rkau_context* context, std::uint32_t frames) {
    std::vector<float> samples(std::size_t{frames} * 2, 99.0F);
    rkau_context_render(context, samples.data(), frames);
    float result = 0.0F;
    for (const float sample : samples) {
        result = std::max(result, std::abs(sample));
    }
    return result;
}

} // namespace

TEST_CASE("without vorbis, an ogg vorbis file loads with the warning of an unknown format") {
    TestHost host;
    host.files.add("events.toml", "[events.decoded]\nsounds = ['tone.ogg']\nload = 'decoded'\n"
                                  "[events.compressed]\nsounds = ['tone.ogg']\n");
    host.files.add("tone.ogg", rakit::test::golden_bytes("input_vorbis_tone_mono.ogg"));
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    CHECK(host.diagnostics.text() ==
          "warning events.toml:2:11 cannot use the sound file 'tone.ogg': the file is not a WAV "
          "file\n"
          "warning events.toml:5:11 cannot use the sound file 'tone.ogg': the file is not a WAV "
          "file\n");
    for (const std::string_view event : {"decoded", "compressed"}) {
        play(context.get(), event);
        update(context.get());
        CHECK(peak(context.get(), 4800) == 0.0F);
    }
}

TEST_CASE("without vorbis, an ogg vorbis stream plays nothing and closes") {
    TestHost host;
    const std::string bytes = rakit::test::golden_bytes("input_vorbis_tone_mono.ogg");
    host.files.add("events.toml", "[events.stream]\nsounds = ['tone.ogg']\nload = 'stream'\n");
    host.streams.add("tone.ogg", bytes);
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    const rkau_instance instance = play(context.get(), "stream");
    update(context.get());
    CHECK(peak(context.get(), 4800) == 0.0F);
    update(context.get());
    CHECK(rkau_instance_stop(context.get(), instance, 0.0F) == RKAU_ERROR_STALE_HANDLE);
    CHECK(host.streams.open_streams() == 0);
}
