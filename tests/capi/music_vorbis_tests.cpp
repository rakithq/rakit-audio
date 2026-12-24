// Tests of the music with Ogg Vorbis files.
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"
#include "test_host.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::constant_wav;
using rakit::test::debug_voices;
using rakit::test::fight;
using rakit::test::fight_section;
using rakit::test::golden_bytes;
using rakit::test::load_key;
using rakit::test::looped_file;
using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::MusicContext;
using rakit::test::peak;
using rakit::test::piece;
using rakit::test::ramp_wav;
using rakit::test::section;
using rakit::test::section_length;

namespace {

// 3 bars of 1 beat at 400 beats per minute.
constexpr std::size_t section_frames = 21600;

// The first `frames` frames of the sound file of the event "whole", decoded.
std::vector<float> whole_file(MusicContext& context, std::size_t frames) {
    const rkau_instance instance = context.play_event("whole");
    context.update();
    std::vector<float> samples = context.render(frames);
    // It ended already when `frames` are the whole file.
    static_cast<void>(rkau_instance_stop(context.get(), instance, 0.0F));
    context.update();
    static_cast<void>(context.render(1));
    return samples;
}

// The largest difference between a section of `bars` bars of 7200 frames with
// the golden file `name`, and the frames of the file.
float loop_error(std::string_view name, std::string_view mode, std::uint32_t bars) {
    MusicContext context;
    context.add("music", golden_bytes(name));
    context.start("[events.whole]\nsounds = ['music']\nload = 'decoded'\n"
                  "[music.fight]\nbpm = 400\nbeats_per_bar = 1\n" +
                  load_key(mode) + "[music.fight.sections.calm]\nbars = " + std::to_string(bars) +
                  "\nlayers = [" + "{ sound = 'music' }" + "]\n");
    const std::size_t length = std::size_t{bars} * 7200;
    const std::size_t frames = (3 * length) + 1000;
    const std::vector<float> played = context.render(frames);
    CHECK(peak(played) > 0.1F);
    CHECK(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
    context.update();
    return max_difference(played, looped_file(whole_file(context, length), frames, length));
}

} // namespace

TEST_CASE("the encoded formats loop by bars, with a short and with a long file") {
    // 0.45 seconds and 6 seconds.
    for (const std::uint32_t bars : {3U, 40U}) {
        for (const std::string_view mode : {"compressed", "stream"}) {
            CHECK(loop_error("input_vorbis_intro_loop.ogg", mode, bars) < 1e-5F);
            CHECK(loop_error("input_adpcm_loop_stereo.wav", mode, bars) < 1e-5F);
        }
    }
}

TEST_CASE("an Ogg Vorbis file plays its ending when the music leaves the section") {
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        MusicContext context;
        // 2.5 seconds, and a section of 0.45 seconds.
        context.add("music", golden_bytes("input_vorbis_intro_loop.ogg"));
        context.add("zero.wav", constant_wav(0.0, 7200));
        context.start("[events.whole]\nsounds = ['music']\nload = 'decoded'\n"
                      "[music.fight]\nbpm = 400\nbeats_per_bar = 1\n" +
                      load_key(mode) +
                      "[music.fight.sections.calm]\nbars = 3\n"
                      "layers = [{ sound = 'music' }]\n"
                      "[music.fight.sections.quiet]\nbars = 3\n"
                      "layers = [{ sound = 'zero.wav' }]\nchange_at = 'end'\n");
        constexpr std::size_t frames = 120000;
        static_cast<void>(context.render(section_frames));
        REQUIRE(context.play("quiet") == RKAU_OK);
        context.settle();
        const std::vector<float> played = context.render(frames);
        CHECK(peak(std::span(played).subspan(section_frames)) > 0.05F);
        CHECK(max_difference(played, whole_file(context, frames)) < 1e-5F);
    }
}

TEST_CASE("the music takes the decoders of the sounds of the game") {
    MusicContext context([](rkau_context_desc& desc) { desc.max_decoders = 2; });
    context.add("tone.ogg", golden_bytes("input_vorbis_tone_mono.ogg"));
    REQUIRE(
        context.load("[events.tone]\nsounds = ['tone.ogg']\nloop = true\n" +
                     piece("fight", load_key("compressed")) +
                     section("fight", "calm", "{ sound = 'tone.ogg' }, { sound = 'tone.ogg' }") +
                     section("fight", "three",
                             "{ sound = 'tone.ogg' }, { sound = 'tone.ogg' }, "
                             "{ sound = 'tone.ogg' }")) == RKAU_OK);
    static_cast<void>(context.play_event("tone"));
    static_cast<void>(context.play_event("tone"));
    context.settle();
    static_cast<void>(context.render(480));
    CHECK(context.play("three") == RKAU_ERROR_POOL_FULL);
    REQUIRE(context.play("calm") == RKAU_OK);
    static_cast<void>(context.render(9600));
    for (const rkau_debug_voice& voice : debug_voices(context)) {
        CHECK((voice.state == RKAU_INSTANCE_STATE_PLAYING) == (voice.event == 0));
    }
}

TEST_CASE("the music starts a ducking rule only when it plays") {
    MusicContext context;
    context.add("ramp.wav", ramp_wav(section_length));
    // The search for the length of this file takes more reads.
    context.add("tone.ogg", golden_bytes("input_vorbis_loop_stereo.ogg"));
    context.add("one.wav", constant_wav(0.25, 480000));
    REQUIRE(context.load_mix("[bus.music]\n[bus.game]\n[[ducking]]\nwhen = 'music'\n"
                             "target = 'game'\namount_db = 90\nattack_ms = 0\n") == RKAU_OK);
    REQUIRE(context.load("[events.game]\nsounds = ['one.wav']\nbus = 'game'\nload = 'decoded'\n" +
                         piece("fight", load_key("stream") + "bus = 'music'\nvolume_db = -90\n") +
                         section("fight", "calm",
                                 "{ sound = 'ramp.wav' }, { sound = 'tone.ogg' }")) == RKAU_OK);
    static_cast<void>(context.play_event("game"));
    context.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(context.play() == RKAU_OK);
    int waits = 0;
    while (std::abs(context.late_frame().back() - 0.25F) < 0.001F && waits < 100) {
        ++waits;
        context.host.streams.complete_reads(1);
    }
    // The other sound gets quieter when the two layers are ready, not before.
    CHECK(waits > 1);
    const std::vector<rkau_debug_voice> voices = debug_voices(context);
    REQUIRE(voices.size() == 3);
    static_cast<void>(context.late_frame());
    for (const rkau_debug_voice& voice : voices) {
        double seconds = 0.0;
        CHECK(rkau_instance_get_play_position(context.get(), voice.instance, &seconds) == RKAU_OK);
        CHECK(seconds > 0.0);
    }
}

TEST_CASE("a section waits for the decoders of the music that fades out") {
    MusicContext context([](rkau_context_desc& desc) { desc.max_decoders = 2; });
    context.add("tone.ogg", golden_bytes("input_vorbis_sweep_mono.ogg"));
    context.add("one.wav", constant_wav(0.25, rakit::test::fight_length, 22050));
    context.start(fight("compressed") + fight_section("calm", "tone.ogg") +
                  fight_section("battle", "tone.ogg", "change_at = 'now'") +
                  "[music.fight.sections.win]\nbars = 2\nchange_at = 'now'\nlayers = ["
                  "{ sound = 'tone.ogg', volume_db = -96 }, { sound = 'one.wav' }]\n");
    static_cast<void>(context.render(960));
    CHECK(context.play("battle") == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(960));
    CHECK(debug_voices(context).size() == 2);
    CHECK(context.play("win") == RKAU_OK);
    static_cast<void>(context.render(rakit::test::fight_length));
    CHECK(debug_voices(context).size() == 2);
    // "win" plays, whose second layer is a constant.
    CHECK(std::abs(context.render(480).back() - 0.25F) < 0.001F);
}
