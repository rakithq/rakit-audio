// Tests of the music next to the other parts of a context: the buses, the
// pools, late streams, the debug data and the hot reload.
#include "byte_decoder.hpp"
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "range_context.hpp"
#include "reload_support.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"
#include "wav_chunks.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::byte_file;
using rakit::test::ByteDecoder;
using rakit::test::constant_wav;
using rakit::test::find_music;
using rakit::test::golden_bytes;
using rakit::test::load_key;
using rakit::test::make_wav;
using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::MusicContext;
using rakit::test::peak;
using rakit::test::piece;
using rakit::test::ramp_at;
using rakit::test::ramp_wav;
using rakit::test::section;
using rakit::test::section_length;
using rakit::test::small_blocks;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

constexpr float tolerance = 1e-6F;
constexpr std::string_view two_ramps = "{ sound = 'ramp.wav' }, { sound = 'long.wav' }";

// The piece "fight" with the section "calm" of two layers with ramp_wav().
std::string ramps(std::string_view mode, std::string_view keys = {}) {
    return piece("fight", load_key(mode) + std::string(keys)) + section("fight", "calm", two_ramps);
}

void add_ramps(MusicContext& context) {
    context.add("ramp.wav", ramp_wav(section_length));
    context.add("long.wav", ramp_wav(section_length + 5000));
}

// What the two layers of ramps() play from frame `first` of the music on.
std::vector<float> ramps_from(std::size_t first, std::size_t frames) {
    std::vector<float> samples(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        samples[frame] = 2.0F * ramp_at((first + frame) % section_length);
    }
    return samples;
}

void change_events(MusicContext& context, const std::string& toml) {
    context.host.files.add("events.toml", toml);
    CHECK(rkau_file_changed(context.get(), "events.toml", 11) == RKAU_OK);
}

// The rows of the live instances.
std::vector<rkau_debug_voice> debug_voices(const MusicContext& context) {
    std::vector<rkau_debug_voice> voices(32);
    voices[0].struct_size = sizeof(rkau_debug_voice);
    std::uint32_t count = 0;
    CHECK(rkau_debug_get_voices(context.get(), voices.data(), 32, &count) == RKAU_OK);
    voices.resize(count);
    return voices;
}

std::uint64_t underruns(const MusicContext& context) {
    rkau_debug_counters counters{};
    counters.struct_size = sizeof(counters);
    CHECK(rkau_debug_get_counters(context.get(), &counters) == RKAU_OK);
    return counters.stream_underruns;
}

} // namespace

TEST_CASE("the music waits with its bus and goes on from the same place") {
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        MusicContext context;
        add_ramps(context);
        REQUIRE(context.load_mix("[bus.music]\n") == RKAU_OK);
        context.start(ramps(mode, "bus = 'music'\n"));
        rkau_bus_id music = 0;
        REQUIRE(rkau_bus_find(context.get(), "music", 5, &music) == RKAU_OK);
        static_cast<void>(context.render(9600));
        REQUIRE(rkau_bus_set_paused(context.get(), music, 1) == RKAU_OK);
        context.update();
        // The pause fades out over 5 ms, where the music still plays.
        static_cast<void>(context.render(480));
        CHECK(peak(context.render(48000)) == 0.0F);
        REQUIRE(rkau_bus_set_paused(context.get(), music, 0) == RKAU_OK);
        context.update();
        static_cast<void>(context.render(240));
        CHECK(max_difference(context.render(48000), ramps_from(9600 + 480, 48000)) < tolerance);
    }
}

TEST_CASE("a section that starts on a paused bus plays its layers together after the pause") {
    MusicContext context;
    add_ramps(context);
    REQUIRE(context.load_mix("[bus.music]\n") == RKAU_OK);
    rkau_bus_id music = 0;
    REQUIRE(rkau_bus_find(context.get(), "music", 5, &music) == RKAU_OK);
    REQUIRE(rkau_bus_set_paused(context.get(), music, 1) == RKAU_OK);
    context.start(ramps("stream", "bus = 'music'\n"));
    CHECK(peak(context.render(4800)) == 0.0F);
    REQUIRE(rkau_bus_set_paused(context.get(), music, 0) == RKAU_OK);
    context.update();
    static_cast<void>(context.render(240));
    CHECK(max_difference(context.render(30000), ramps_from(240, 30000)) < tolerance);
}

TEST_CASE("a stop of a bus fades the music, which can start again") {
    MusicContext context;
    context.add("ramp.wav", constant_wav(0.25, section_length));
    context.add("long.wav", constant_wav(0.25, section_length));
    context.start(ramps("decoded"));
    static_cast<void>(context.render(1000));
    rkau_bus_id master = 0;
    REQUIRE(rkau_bus_find(context.get(), "master", 6, &master) == RKAU_OK);
    REQUIRE(rkau_bus_stop_all(context.get(), master, 0.1F) == RKAU_OK);
    context.update();
    const std::vector<float> fade = context.render(4800);
    CHECK(std::abs(fade[2399] - 0.25F) < 0.001F);
    CHECK(peak(context.render(1000)) == 0.0F);
    REQUIRE(context.play() == RKAU_OK);
    context.update();
    CHECK(context.render(100).front() == 0.5F);
}

TEST_CASE("the music keeps its voices when louder sounds play") {
    MusicContext context([](rkau_context_desc& desc) { desc.max_voices = 3; });
    add_ramps(context);
    context.add("loud.wav", constant_wav(1.0, 48000));
    REQUIRE(context.load("[events.loud]\nsounds = ['loud.wav']\nloop = true\npriority = 255\n"
                         "volume_db = -40\n" +
                         ramps("decoded", "volume_db = -60\n")) == RKAU_OK);
    for (int count = 0; count < 8; ++count) {
        static_cast<void>(context.play_event("loud"));
    }
    context.update();
    static_cast<void>(context.render(480));
    REQUIRE(context.play() == RKAU_OK);
    for (int count = 0; count < 8; ++count) {
        static_cast<void>(context.play_event("loud"));
    }
    static_cast<void>(context.render(9600));
    std::uint32_t real_layers = 0;
    std::uint32_t real_events = 0;
    for (const rkau_debug_voice& voice : debug_voices(context)) {
        const bool real = voice.state == RKAU_INSTANCE_STATE_PLAYING;
        real_layers += voice.event == 0 && real ? 1U : 0U;
        real_events += voice.event != 0 && real ? 1U : 0U;
    }
    CHECK(real_layers == 2);
    CHECK(real_events == 1);
}

TEST_CASE("a section starts only when the pools have room for all of its layers") {
    const auto full = [](std::string_view mode, const auto& prepare) {
        MusicContext context(prepare);
        add_ramps(context);
        context.add("one.wav", constant_wav(0.25, section_length));
        context.start(piece("fight", load_key(mode)) +
                      section("fight", "one", "{ sound = 'one.wav' }") +
                      section("fight", "calm", two_ramps));
        CHECK(context.play("calm") == RKAU_ERROR_POOL_FULL);
        // The music plays on, and uses only its own part of the pools.
        CHECK(context.render(48000).back() == 0.25F);
        CHECK(debug_voices(context).size() == 1);
        // After a stop, there is room.
        CHECK(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
        context.update();
        static_cast<void>(context.render(480));
        CHECK(context.play("calm") == RKAU_OK);
        context.settle();
        CHECK(max_difference(context.render(1000), ramps_from(0, 1000)) < tolerance);
    };
    full("decoded", [](rkau_context_desc& desc) { desc.max_instances = 2; });
    full("compressed", [](rkau_context_desc& desc) { desc.max_voices = 2; });
    full("stream", [](rkau_context_desc& desc) { desc.max_streams = 2; });
}

TEST_CASE("a section that waits does not start when the last call has no room") {
    MusicContext context([](rkau_context_desc& desc) { desc.max_streams = 3; });
    context.add("one.wav", constant_wav(0.25, section_length));
    context.add("two.wav", constant_wav(0.5, section_length));
    context.add("ramp.wav", ramp_wav(section_length));
    context.start(piece("fight", load_key("stream")) +
                  section("fight", "calm", "{ sound = 'one.wav' }") +
                  section("fight", "battle", "{ sound = 'two.wav' }") +
                  section("fight", "win", "{ sound = 'ramp.wav' }, { sound = 'ramp.wav' }"));
    REQUIRE(context.play("battle") == RKAU_OK);
    CHECK(context.play("win") == RKAU_ERROR_POOL_FULL);
    context.settle();
    const std::vector<float> played = context.render(24000);
    CHECK(std::ranges::all_of(played, [](float sample) { return sample == 0.25F; }));
    // The section that waited gave its stream back.
    CHECK(context.play("win") == RKAU_OK);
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

TEST_CASE("a layer whose stream is late is silent and then in its place again") {
    // A short delay, and one of more than a pass of the section.
    for (const int late_frames : {20, 170}) {
        MusicContext context([](rkau_context_desc& desc) { small_blocks(desc); });
        add_ramps(context);
        context.start(ramps("stream"));
        context.host.streams.set_mode(MemoryStreams::Mode::deferred);
        std::size_t place = 0;
        bool silent = false;
        for (int count = 0; count < late_frames; ++count, place += 480) {
            const std::vector<float> played = context.late_frame();
            const std::vector<float> wanted = ramps_from(place, 480);
            for (std::size_t frame = 0; frame < played.size(); ++frame) {
                const bool zero = played[frame] == 0.0F;
                silent = silent || zero;
                // Never a frame of another place.
                CHECK(zero || std::abs(played[frame] - wanted[frame]) < tolerance);
            }
        }
        CHECK(silent);
        CHECK(underruns(context) >= 1);
        // The disk is fast again: after a short time, both layers are back.
        static_cast<void>(context.render(9600));
        place += 9600;
        CHECK(max_difference(context.render(60000), ramps_from(place, 60000)) < tolerance);
    }
}

TEST_CASE("a late layer with a high sample rate comes back in its place") {
    for (const std::uint32_t times : {4U, 8U}) {
        MusicContext context;
        // The place of a frame of the output in the ramp is exact.
        std::vector<double> ramp(section_length * times);
        for (std::size_t frame = 0; frame < ramp.size(); ++frame) {
            ramp[frame] = static_cast<double>(frame) / static_cast<double>(ramp.size());
        }
        context.add("fast.wav", make_wav(
                                    WavSpec{
                                        .encoding = WavEncoding::float32,
                                        .channel_count = 1,
                                        .sample_rate = 48000 * times,
                                    },
                                    ramp));
        context.start(piece("fight", load_key("stream")) +
                      section("fight", "calm", "{ sound = 'fast.wav' }"));
        context.host.streams.set_mode(MemoryStreams::Mode::deferred);
        for (int count = 0; count < 40; ++count) {
            static_cast<void>(context.late_frame());
        }
        CHECK(underruns(context) >= 1);
        static_cast<void>(context.render(48000));
        // 40 game frames of 480 frames, and 48000 frames.
        const std::size_t place = ((40 * 480) + 48000) % section_length;
        const std::vector<float> played = context.render(480);
        std::vector<float> wanted(played.size());
        for (std::size_t frame = 0; frame < wanted.size(); ++frame) {
            wanted[frame] = static_cast<float>(place + frame) / static_cast<float>(section_length);
        }
        CHECK(max_difference(played, wanted) < tolerance);
    }
}

TEST_CASE("a layer whose reads fail does not stop the others") {
    MusicContext context;
    context.add("ramp.wav", ramp_wav(section_length));
    context.host.files.add("long.wav", "not a sound");
    context.host.streams.add("long.wav", "not a sound");
    context.start(ramps("stream"));
    std::vector<float> wanted = ramps_from(0, 30000);
    for (float& sample : wanted) {
        sample /= 2.0F;
    }
    CHECK(max_difference(context.render(30000), wanted) < tolerance);
}

TEST_CASE("a stream with another sample rate than the first layer does not play") {
    MusicContext context;
    context.add("ramp.wav", ramp_wav(section_length));
    context.add("long.wav", constant_wav(0.5, 44100, 44100));
    context.start(ramps("stream"));
    std::vector<float> wanted = ramps_from(0, 30000);
    for (float& sample : wanted) {
        sample /= 2.0F;
    }
    CHECK(max_difference(context.render(30000), wanted) < tolerance);
    CHECK(context.host.diagnostics.text() ==
          "warning long.wav:0:0 the stream has another sample rate than the first layer of its "
          "section; the section plays without it\n");
}

TEST_CASE("a music file that is not there ends the music, which can start later") {
    MusicContext context;
    context.host.files.add("ramp.wav", "not a sound");
    context.host.streams.add("ramp.wav", "not a sound");
    context.host.files.add("long.wav", "not a sound");
    context.host.streams.add("long.wav", "not a sound");
    context.start(ramps("stream"));
    CHECK(peak(context.render(4800)) == 0.0F);
    CHECK(debug_voices(context).empty());
    add_ramps(context);
    REQUIRE(context.play() == RKAU_OK);
    context.settle();
    CHECK(max_difference(context.render(1000), ramps_from(0, 1000)) < tolerance);
}

TEST_CASE("the debug data show the layers of the music") {
    MusicContext context;
    add_ramps(context);
    REQUIRE(context.load_mix("[bus.music]\n") == RKAU_OK);
    context.start(ramps("decoded", "bus = 'music'\n"));
    static_cast<void>(context.render(4800));
    const std::vector<rkau_debug_voice> voices = debug_voices(context);
    REQUIRE(voices.size() == 2);
    for (const rkau_debug_voice& voice : voices) {
        CHECK(voice.event == 0);
        CHECK(std::string_view(voice.event_name, voice.event_name_length) == "fight");
        CHECK(std::string_view(voice.bus_name, voice.bus_name_length) == "music");
        CHECK(voice.state == RKAU_INSTANCE_STATE_PLAYING);
    }
    CHECK(max_difference(context.render(4800), ramps_from(4800, 4800)) < tolerance);
}

TEST_CASE("the instance functions do not change a layer of the music") {
    MusicContext context;
    add_ramps(context);
    context.start(ramps("decoded"));
    static_cast<void>(context.render(4800));
    for (const rkau_debug_voice& voice : debug_voices(context)) {
        const rkau_instance layer = voice.instance;
        CHECK(rkau_instance_stop(context.get(), layer, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
        CHECK(rkau_instance_end_loop(context.get(), layer) == RKAU_ERROR_INVALID_ARGUMENT);
        CHECK(rkau_instance_set_paused(context.get(), layer, 1) == RKAU_ERROR_INVALID_ARGUMENT);
        CHECK(rkau_instance_set_param(context.get(), layer, 1, 0.5F) ==
              RKAU_ERROR_INVALID_ARGUMENT);
        double seconds = 0.0;
        CHECK(rkau_instance_get_play_position(context.get(), layer, &seconds) == RKAU_OK);
        CHECK(std::abs(seconds - 0.1) < 0.011);
    }
    CHECK(max_difference(context.render(4800), ramps_from(4800, 4800)) < tolerance);
}

TEST_CASE("the music gives no notifications") {
    int notifications = 0;
    MusicContext context([&notifications](rkau_context_desc& desc) {
        desc.notifications.user_data = &notifications;
        desc.notifications.notify = [](void* user_data, const rkau_notification*) {
            ++*static_cast<int*>(user_data);
        };
    });
    context.add("ramp.wav",
                rakit::test::with_chunks(
                    ramp_wav(section_length),
                    rakit::test::marker_chunks({{.id = 1, .position = 100, .name = "one"}})));
    context.add("long.wav", ramp_wav(section_length));
    context.start(ramps("decoded"));
    static_cast<void>(context.render(30000));
    REQUIRE(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
    static_cast<void>(context.render(4800));
    CHECK(notifications == 0);
}

TEST_CASE("a layer does not give the markers of the stream before it") {
    int notifications = 0;
    MusicContext context([&notifications](rkau_context_desc& desc) {
        desc.max_streams = 1;
        desc.notifications.user_data = &notifications;
        desc.notifications.notify = [](void* user_data, const rkau_notification*) {
            ++*static_cast<int*>(user_data);
        };
    });
    context.add("marked.wav",
                rakit::test::with_chunks(
                    ramp_wav(4800),
                    rakit::test::marker_chunks({{.id = 1, .position = 100, .name = "one"}})));
    context.add("ramp.wav", ramp_wav(section_length));
    REQUIRE(context.load("[events.line]\nsounds = ['marked.wav']\nload = 'stream'\n" +
                         piece("fight", load_key("stream")) +
                         section("fight", "calm", "{ sound = 'ramp.wav' }")) == RKAU_OK);
    static_cast<void>(context.play_event("line"));
    context.settle();
    static_cast<void>(context.render(9600));
    // The marker and the end of the event.
    CHECK(notifications == 2);
    REQUIRE(context.play() == RKAU_OK);
    context.settle();
    CHECK(peak(context.render(9600)) > 0.0F);
    CHECK(notifications == 2);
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

TEST_CASE("the end of the loop of an event stays correct after music with the same file") {
    MusicContext context;
    context.add("ramp.wav", rakit::test::with_chunks(ramp_wav(48000),
                                                     rakit::test::loop_chunk({{.last = 29999}})));
    context.start("[events.loop]\nsounds = ['ramp.wav']\nload = 'stream'\nloop = true\n" +
                  piece("fight", load_key("stream")) +
                  section("fight", "calm", "{ sound = 'ramp.wav' }"));
    static_cast<void>(context.render(4800));
    REQUIRE(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(480));
    const rkau_instance loop = context.play_event("loop");
    context.settle();
    REQUIRE(rkau_instance_end_loop(context.get(), loop) == RKAU_OK);
    context.update();
    const std::vector<float> samples = context.render(48000);
    std::vector<float> wanted(48000);
    for (std::size_t frame = 0; frame < wanted.size(); ++frame) {
        wanted[frame] = ramp_at(frame);
    }
    CHECK(max_difference(samples, wanted) < tolerance);
}

TEST_CASE("a render after a long delay decodes only a short part of the music") {
    ByteDecoder decoder;
    MusicContext context;
    decoder.add_to(context.get());
    context.add("music.tst", byte_file(480000));
    context.start("[music.fight]\nbpm = 120\n" + load_key("stream") +
                  "[music.fight.sections.calm]\nbars = 5\nlayers = [{ sound = 'music.tst' }]\n");
    context.host.streams.set_mode(MemoryStreams::Mode::deferred);
    while (underruns(context) == 0) {
        static_cast<void>(context.late_frame());
    }
    for (int count = 0; count < 300; ++count) {
        static_cast<void>(context.late_frame());
    }
    // The render of 480 frames after the reads.
    context.host.streams.complete_reads();
    decoder.decoded_frames = 0;
    static_cast<void>(context.late_frame());
    CHECK(decoder.decoded_frames > 0);
    CHECK(decoder.decoded_frames < 8192);
}

TEST_CASE("the music goes back to its bus when its piece is in the event file again") {
    MusicContext context;
    context.add("one.wav", constant_wav(0.25, section_length));
    const std::string music = piece("fight", "load = 'decoded'\nbus = 'music'\n") +
                              section("fight", "calm", "{ sound = 'one.wav' }");
    REQUIRE(context.load_mix("[bus.music]\nvolume_db = -96\n") == RKAU_OK);
    context.start(music);
    static_cast<void>(context.render(9600));
    CHECK(context.change("events.toml", "") == RKAU_OK);
    CHECK(context.change("mix.toml", "[bus.other]\n") == RKAU_OK);
    CHECK(context.change("mix.toml", "[bus.music]\nvolume_db = -96\n") == RKAU_OK);
    static_cast<void>(context.render(9600));
    CHECK(context.change("events.toml", music) == RKAU_OK);
    static_cast<void>(context.render(9600));
    CHECK(context.render(480).back() < 0.0001F);
}

TEST_CASE("the music goes back to its bus when the bus is in the mix again") {
    MusicContext context;
    context.add("one.wav", constant_wav(0.25, section_length));
    const std::string layers = section("fight", "calm", "{ sound = 'one.wav' }");
    REQUIRE(context.load_mix("[bus.music]\nvolume_db = -96\n[bus.other]\n") == RKAU_OK);
    context.start(piece("fight", "load = 'decoded'\nbus = 'music'\n") + layers);
    const auto level = [&context] {
        static_cast<void>(context.render(9600));
        return context.render(480).back();
    };
    CHECK(level() < 0.0001F);
    // A change of the event file that keeps the bus does not count.
    CHECK(context.change("events.toml",
                         piece("fight", "load = 'decoded'\nbus = 'music'\nvolume_db = -1\n") +
                             layers) == RKAU_OK);
    // Also when the piece had another bus for a moment.
    CHECK(context.change("events.toml",
                         piece("fight", "load = 'decoded'\nbus = 'other'\n") + layers) == RKAU_OK);
    CHECK(context.change("events.toml",
                         piece("fight", "load = 'decoded'\nbus = 'music'\n") + layers) == RKAU_OK);
    CHECK(context.change("mix.toml", "[bus.musik]\nvolume_db = -96\n[bus.other]\n") == RKAU_OK);
    CHECK(level() == 0.25F);
    CHECK(context.change("mix.toml", "[bus.music]\nvolume_db = -96\n[bus.other]\n") == RKAU_OK);
    CHECK(level() < 0.0001F);
    // Another bus of the piece counts from its next start on.
    CHECK(context.change("events.toml",
                         piece("fight", "load = 'decoded'\nbus = 'other'\n") + layers) == RKAU_OK);
    CHECK(context.change("mix.toml", "[bus.other]\n[bus.music]\nvolume_db = -96\n") == RKAU_OK);
    CHECK(level() < 0.0001F);
    REQUIRE(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
    REQUIRE(context.play() == RKAU_OK);
    context.update();
    CHECK(level() == 0.25F);
}

TEST_CASE("the music plays on over a reload of the mix") {
    MusicContext context;
    add_ramps(context);
    REQUIRE(context.load_mix("[bus.music]\n") == RKAU_OK);
    context.start(ramps("stream", "bus = 'music'\n"));
    static_cast<void>(context.render(4800));
    context.host.files.add("mix.toml", "[bus.music]\nvolume_db = -6\n");
    REQUIRE(rkau_file_changed(context.get(), "mix.toml", 8) == RKAU_OK);
    static_cast<void>(context.render(4800));
    std::vector<float> wanted = ramps_from(9600, 4800);
    for (float& sample : wanted) {
        sample *= static_cast<float>(rakit::test::gain_of(-6.0));
    }
    CHECK(max_difference(context.render(4800), wanted) < 1e-5F);
    // The bus is gone: the music plays on the master bus.
    context.host.files.add("mix.toml", "[bus.other]\nvolume_db = -20\n");
    REQUIRE(rkau_file_changed(context.get(), "mix.toml", 8) == RKAU_OK);
    static_cast<void>(context.render(4800));
    CHECK(max_difference(context.render(4800), ramps_from(19200, 4800)) < tolerance);
}

TEST_CASE("the music plays on over a reload of its files, and starts with the new ones") {
    for (const std::string_view mode : {"decoded", "stream"}) {
        MusicContext context;
        add_ramps(context);
        context.start(ramps(mode));
        static_cast<void>(context.render(4800));
        // The piece gets a new section, and the start section goes.
        context.add("ramp.wav", constant_wav(0.25, section_length));
        CHECK(rkau_file_changed(context.get(), "ramp.wav", 8) == RKAU_OK);
        change_events(context, piece("fight", load_key(mode)) +
                                   section("fight", "battle", "{ sound = 'ramp.wav' }"));
        CHECK(max_difference(context.render(48000), ramps_from(4800, 48000)) < tolerance);
        CHECK(context.play("battle") == RKAU_OK);
        context.settle();
        static_cast<void>(context.render(24000));
        CHECK(context.render(1000).back() == 0.25F);
    }
}

TEST_CASE("the music plays on when its piece is gone, which cannot start any more") {
    MusicContext context;
    add_ramps(context);
    context.start(ramps("stream"));
    static_cast<void>(context.render(4800));
    const rkau_music_id fight = find_music(context.get(), "fight");
    change_events(context, "");
    CHECK(rkau_music_play(context.get(), fight, 0) == RKAU_ERROR_NOT_FOUND);
    CHECK(max_difference(context.render(48000), ramps_from(4800, 48000)) < tolerance);
    CHECK(debug_voices(context).size() == 2);
}

TEST_CASE("the music allocates nothing after the load") {
    for (const std::string_view mode : {"decoded", "compressed", "stream"}) {
        MusicContext context;
        add_ramps(context);
        context.start(ramps(mode));
        const std::size_t before = context.host.allocator.total_allocations();
        static_cast<void>(context.render(30000));
        CHECK(rkau_music_stop(context.get(), 0.1F) == RKAU_OK);
        CHECK(context.play() == RKAU_OK);
        static_cast<void>(context.render(30000));
        CHECK(context.host.allocator.total_allocations() == before);
    }
}
