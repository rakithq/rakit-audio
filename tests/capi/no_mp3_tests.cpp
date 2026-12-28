// The tests of a build with RAKIT_AUDIO_MP3=OFF, which has no MP3 decoder: an
// MP3 file is a file of no known format. Only that build compiles this file
// (tests/CMakeLists.txt). decoder_plugin_tests.cpp plays an MP3 file with a
// decoder plug-in in each build.
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"

#include <string>
#include <string_view>

using rakit::test::golden_bytes;
using rakit::test::MixContext;
using rakit::test::peak;

TEST_CASE("without mp3, an MP3 file loads with the warning of an unknown format") {
    MixContext context;
    context.host.files.add("tone.mp3", golden_bytes("input_mp3_tone_mono.mp3"));
    // With a tag at its start.
    context.host.files.add("chord.mp3", golden_bytes("input_mp3_chord_stereo.mp3"));
    REQUIRE(context.load_events("[events.decoded]\nsounds = ['tone.mp3']\nload = 'decoded'\n"
                                "[events.compressed]\nsounds = ['chord.mp3']\n") == RKAU_OK);
    CHECK(context.host.diagnostics.text() ==
          "warning events.toml:2:11 cannot use the sound file 'tone.mp3': the file is not a WAV "
          "file\n"
          "warning events.toml:5:11 cannot use the sound file 'chord.mp3': the file is not a WAV "
          "file\n");
    for (const std::string_view event : {"decoded", "compressed"}) {
        static_cast<void>(context.play(event));
        context.update();
        CHECK(peak(context.render(4800)) == 0.0F);
    }
}

TEST_CASE("without mp3, an MP3 stream plays nothing and closes") {
    MixContext context;
    context.host.streams.add("tone.mp3", golden_bytes("input_mp3_tone_mono.mp3"));
    REQUIRE(context.load_events("[events.stream]\nsounds = ['tone.mp3']\nload = 'stream'\n") ==
            RKAU_OK);
    static_cast<void>(context.play("stream"));
    context.update();
    CHECK(peak(context.render(4800)) == 0.0F);
    context.update();
    CHECK(context.host.streams.open_streams() == 0);
}
