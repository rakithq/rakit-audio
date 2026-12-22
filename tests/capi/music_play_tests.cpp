// Tests of the music that plays (rkau_music_play, rkau_music_stop): the start
// of the layers, their loop by bars, and the stop.
#include "byte_decoder.hpp"
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"
#include "test_host.hpp"
#include "tone_measure.hpp"
#include "wav_bytes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using rakit::test::byte_file;
using rakit::test::ByteDecoder;
using rakit::test::constant_wav;
using rakit::test::find_music;
using rakit::test::find_section;
using rakit::test::golden_bytes;
using rakit::test::largest_step;
using rakit::test::load_key;
using rakit::test::make_wav;
using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::MusicContext;
using rakit::test::one_layer;
using rakit::test::piece;
using rakit::test::ramp_at;
using rakit::test::ramp_wav;
using rakit::test::section;
using rakit::test::section_length;
using rakit::test::tone_wav;
using rakit::test::value_at;
using rakit::test::WavEncoding;
using rakit::test::WavSpec;

namespace {

constexpr std::array<std::string_view, 3> load_modes{"decoded", "compressed", "stream"};
constexpr float tolerance = 1e-6F;

// The layer with the sound file `name`.
std::string layer(std::string_view name) {
    return "{ sound = '" + std::string(name) + "' }";
}

// What `layers` layers with ramp_wav() play in `frames` frames, for passes of
// `length` frames.
std::vector<float> looped_ramp(std::size_t frames, std::size_t length, float layers) {
    std::vector<float> samples(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        samples[frame] = layers * ramp_at(frame % length);
    }
    return samples;
}

// What one layer with ramp_wav() plays in its first pass from `first` on.
std::vector<float> ramp_from(std::size_t first, std::size_t frames) {
    std::vector<float> samples(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        samples[frame] = ramp_at(first + frame);
    }
    return samples;
}

// The left channel of the frames of a file, looped with passes of `length`
// frames: silence follows its last frame.
std::vector<float> looped_file(const std::vector<float>& file, std::size_t frames,
                               std::size_t length) {
    std::vector<float> samples(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        const std::size_t index = frame % length;
        samples[frame] = index < file.size() ? file[index] : 0.0F;
    }
    return samples;
}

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
                  "\nlayers = [" + layer("music") + "]\n");
    const std::size_t length = std::size_t{bars} * 7200;
    const std::size_t frames = (3 * length) + 1000;
    const std::vector<float> played = context.render(frames);
    CHECK(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
    context.update();
    return max_difference(played, looped_file(whole_file(context, length), frames, length));
}

// Plays two layers of 44100 frames per second that are each other's opposite,
// which must be silent together, and then gives what the first one plays.
std::vector<float> play_44k(std::string_view mode) {
    MusicContext context;
    const WavSpec spec{
        .encoding = WavEncoding::float32,
        .channel_count = 1,
        .sample_rate = 44100,
    };
    context.add("one.wav", make_wav(spec, rakit::test::sine(22050, 1, 1000.0, 0.25)));
    context.add("two.wav", make_wav(spec, rakit::test::sine(30000, 1, 1000.0, -0.25)));
    context.start(piece("fight", load_key(mode)) +
                  section("fight", "calm", layer("one.wav") + "," + layer("two.wav")) +
                  section("fight", "one", layer("one.wav")));
    const std::vector<float> silence = context.render(10 * section_length);
    CHECK(max_difference(silence, std::vector<float>(silence.size())) < tolerance);
    CHECK(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
    CHECK(context.play("one") == RKAU_OK);
    context.settle();
    // The first frame between two frames of the sound file: before frame 0, a
    // decoded loop has its last frame, and a stream has silence.
    static_cast<void>(context.render(2));
    return context.render(3 * section_length);
}

} // namespace

TEST_CASE("the layers of a section start on one frame and repeat after its bars") {
    for (const std::string_view mode : load_modes) {
        MusicContext context;
        // The second file goes on after the last bar.
        context.add("exact.wav", ramp_wav(section_length));
        context.add("long.wav", ramp_wav(section_length + 6000));
        context.start(piece("fight", load_key(mode)) +
                      section("fight", "calm", layer("exact.wav") + "," + layer("long.wav")));
        const std::size_t frames = (4 * section_length) + 100;
        CHECK(max_difference(context.render(frames), looped_ramp(frames, section_length, 2.0F)) <
              tolerance);
        CHECK(context.host.diagnostics.text().empty());
    }
}

TEST_CASE("each pass has the whole frames of the bars when they are no whole number") {
    // 60 / 170 seconds are 16941.18 frames.
    constexpr std::size_t length = 16941;
    for (const std::string_view mode : load_modes) {
        MusicContext context;
        context.add("exact.wav", ramp_wav(length));
        context.add("more.wav", ramp_wav(length + 1));
        context.start("[music.fight]\nbpm = 170\nbeats_per_bar = 1\n" + load_key(mode) +
                      section("fight", "calm", layer("exact.wav") + "," + layer("more.wav")));
        const std::size_t frames = 40 * length;
        CHECK(max_difference(context.render(frames), looped_ramp(frames, length, 2.0F)) <
              tolerance);
        CHECK(context.host.diagnostics.text().empty());
    }
}

TEST_CASE("layers with another sample rate than the output stay together") {
    const std::vector<float> decoded = play_44k("decoded");
    CHECK(largest_step(decoded) > 0.02F);
    CHECK(max_difference(play_44k("compressed"), decoded) < tolerance);
    CHECK(max_difference(play_44k("stream"), decoded) < tolerance);
}

TEST_CASE("a sound file that is shorter than its section is silent up to the last bar") {
    for (const std::string_view mode : load_modes) {
        MusicContext context;
        constexpr std::size_t length = 10007;
        context.add("short.wav", ramp_wav(length));
        context.add("exact.wav", ramp_wav(section_length));
        context.start(piece("fight", load_key(mode)) +
                      section("fight", "calm", layer("exact.wav") + "," + layer("short.wav")));
        constexpr std::size_t frames = 4 * section_length;
        std::vector<float> expected = looped_ramp(frames, section_length, 1.0F);
        for (std::size_t frame = 0; frame < frames; ++frame) {
            const std::size_t index = frame % section_length;
            expected[frame] += index < length ? ramp_at(index) : 0.0F;
        }
        CHECK(max_difference(context.render(frames), expected) < tolerance);
        const std::string warning = context.host.diagnostics.text();
        CHECK(warning.contains(
            "fewer frames than the bars of its section; the rest of the section is silent"));
        CHECK(std::ranges::count(warning, '\n') == 1);
    }
}

TEST_CASE("the encoded formats loop by bars, with a short and with a long file") {
    // 0.45 seconds and 6 seconds.
    for (const std::uint32_t bars : {3U, 40U}) {
        for (const std::string_view mode : {"compressed", "stream"}) {
            CHECK(loop_error("input_vorbis_intro_loop.ogg", mode, bars) < 1e-5F);
            CHECK(loop_error("input_adpcm_loop_stereo.wav", mode, bars) < 1e-5F);
        }
    }
}

TEST_CASE("a file of a decoder plug-in loops by bars, also when it does not tell its length") {
    // Whole units of the decoder: shorter than the section, as long, longer, and
    // longer than the memory of a stream.
    for (const std::size_t samples :
         {std::size_t{9024}, section_length, std::size_t{29056}, std::size_t{240000}}) {
        std::vector<float> file(samples);
        for (std::size_t frame = 0; frame < samples; ++frame) {
            file[frame] = value_at(frame);
        }
        for (const auto& [mode, hides] : {
                 std::pair{"compressed", false},
                 std::pair{"stream", false},
                 std::pair{"stream", true},
             }) {
            ByteDecoder decoder;
            decoder.unit = 64;
            decoder.hides_frame_count = hides;
            MusicContext context;
            decoder.add_to(context.get());
            context.add("music.tst", byte_file(samples));
            context.start(piece("fight", load_key(mode)) +
                          section("fight", "calm", layer("music.tst")));
            const std::size_t frames = (3 * section_length) + 1000;
            CHECK(max_difference(context.render(frames),
                                 looped_file(file, frames, section_length)) < tolerance);
        }
    }
}

TEST_CASE("a file that ends before the length that it tells is silent up to the last bar") {
    constexpr std::size_t samples = 9024;
    std::vector<float> file(samples);
    for (std::size_t frame = 0; frame < samples; ++frame) {
        file[frame] = value_at(frame);
    }
    for (const std::string_view mode : {"compressed", "stream"}) {
        ByteDecoder decoder;
        decoder.unit = 64;
        decoder.extra_frames = 5000;
        MusicContext context;
        decoder.add_to(context.get());
        context.add("music.tst", byte_file(samples));
        context.start(piece("fight", load_key(mode)) +
                      section("fight", "calm", layer("music.tst")));
        const std::vector<float> played = context.render(3 * section_length);
        CHECK(max_difference(played, looped_file(file, played.size(), section_length)) < tolerance);
    }
}

TEST_CASE("a plug-in never gets a seek to a frame after the end of its file") {
    for (const std::string_view mode : {"compressed", "stream"}) {
        ByteDecoder decoder;
        MusicContext context;
        decoder.add_to(context.get());
        context.add("music.tst", byte_file(9000));
        context.start(piece("fight", load_key(mode)) +
                      section("fight", "calm", layer("music.tst")));
        static_cast<void>(context.render(3 * section_length));
        CHECK(decoder.seeks_past_end == 0);
    }
}

TEST_CASE("the layers start on one frame when the command queue is too small for all of them") {
    MusicContext context([](rkau_context_desc& desc) { desc.max_commands = 2; });
    context.add("ramp.wav", ramp_wav(section_length));
    std::string layers;
    for (int count = 0; count < 8; ++count) {
        layers += layer("ramp.wav") + ",";
    }
    REQUIRE(context.load(piece("fight") + section("fight", "calm", layers)) == RKAU_OK);
    REQUIRE(context.play() == RKAU_OK);
    std::vector<float> samples = context.render(10000);
    const auto start = std::ranges::find_if(samples, [](float sample) { return sample != 0.0F; });
    REQUIRE(start != samples.end());
    // The queue took the starts of four updates.
    CHECK(start - samples.begin() >= std::ptrdiff_t{4} * 480);
    samples.erase(samples.begin(), start);
    CHECK(max_difference(samples, looped_ramp(samples.size(), section_length, 8.0F)) < tolerance);
}

TEST_CASE("the layers wait for the stream that is ready last") {
    MusicContext context;
    context.add("ramp.wav", ramp_wav(section_length));
    context.add("long.wav", ramp_wav(section_length + 48000));
    REQUIRE(context.load(piece("fight", load_key("stream")) +
                         section("fight", "calm", layer("ramp.wav") + "," + layer("long.wav"))) ==
            RKAU_OK);
    context.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(context.play() == RKAU_OK);
    // The host completes one read for each update.
    std::vector<float> samples;
    for (int count = 0; count < 40; ++count) {
        const std::vector<float> block = context.late_frame();
        samples.insert(samples.end(), block.begin(), block.end());
        context.host.streams.complete_reads(1);
    }
    const auto start = std::ranges::find_if(samples, [](float sample) { return sample != 0.0F; });
    CHECK(start - samples.begin() > std::ptrdiff_t{4} * 480);
    samples.erase(samples.begin(), start);
    REQUIRE(samples.size() >= 480);
    CHECK(max_difference(samples, looped_ramp(samples.size(), section_length, 2.0F)) < tolerance);
}

TEST_CASE("the volumes of the piece and of the layer add up") {
    MusicContext context;
    context.add("one.wav", constant_wav(0.25, section_length));
    REQUIRE(context.load(piece("fight", "load = 'decoded'\nvolume_db = -6\n") +
                         section("fight", "calm", "{ sound = 'one.wav', volume_db = 3 }")) ==
            RKAU_OK);
    REQUIRE(context.play() == RKAU_OK);
    context.update();
    CHECK(rakit::test::near(static_cast<double>(context.render(1000).back()),
                            0.25 * rakit::test::gain_of(-3.0)));
}

TEST_CASE("a stop fades the music out with no click, and the music can start again") {
    for (const std::string_view mode : load_modes) {
        MusicContext context;
        context.add("one.wav", constant_wav(0.25, section_length));
        context.add("two.wav", constant_wav(0.25, section_length));
        CHECK(rkau_music_stop(context.get(), 1.0F) == RKAU_OK);
        context.start(piece("fight", load_key(mode)) +
                      section("fight", "calm", layer("one.wav") + "," + layer("two.wav")));
        CHECK(context.render(1000).back() == 0.5F);
        CHECK(rkau_music_stop(context.get(), 0.1F) == RKAU_OK);
        context.update();
        // A straight fade of 4800 frames.
        const std::vector<float> fade = context.render(4800);
        CHECK(largest_step(fade) < 0.00011F);
        CHECK(std::abs(fade[2399] - 0.25F) < 0.001F);
        CHECK(fade.back() < 0.001F);
        CHECK(rakit::test::peak(context.render(2000)) == 0.0F);
        REQUIRE(context.play() == RKAU_OK);
        context.settle();
        CHECK(context.render(1000).front() == 0.5F);
    }
}

TEST_CASE("the music starts again while the last one fades out") {
    MusicContext context;
    context.add("ramp.wav", ramp_wav(section_length));
    REQUIRE(context.load(piece("fight") + section("fight", "calm", layer("ramp.wav"))) == RKAU_OK);
    REQUIRE(context.play() == RKAU_OK);
    context.update();
    static_cast<void>(context.render(1000));
    REQUIRE(rkau_music_stop(context.get(), 0.05F) == RKAU_OK);
    REQUIRE(context.play() == RKAU_OK);
    context.update();
    static_cast<void>(context.render(4800));
    CHECK(max_difference(context.render(100), ramp_from(4800, 100)) < tolerance);
    // A second stop never makes the fade longer.
    REQUIRE(rkau_music_stop(context.get(), 0.01F) == RKAU_OK);
    context.update();
    REQUIRE(rkau_music_stop(context.get(), 10.0F) == RKAU_OK);
    context.update();
    static_cast<void>(context.render(480));
    CHECK(rakit::test::peak(context.render(1000)) == 0.0F);
}

TEST_CASE("music that is stopped before it starts plays with the next call") {
    for (const std::string_view mode : load_modes) {
        MusicContext context;
        context.add("one.wav", constant_wav(0.25, section_length));
        REQUIRE(context.load(piece("fight", load_key(mode)) +
                             section("fight", "calm", layer("one.wav"))) == RKAU_OK);
        REQUIRE(context.play() == RKAU_OK);
        REQUIRE(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
        REQUIRE(context.play() == RKAU_OK);
        context.settle();
        CHECK(context.render(1000).back() == 0.25F);
    }
}

TEST_CASE("music whose bus stops while its files open plays with the next call") {
    MusicContext context;
    context.add("one.wav", constant_wav(0.25, section_length));
    REQUIRE(context.load(piece("fight", load_key("stream")) +
                         section("fight", "calm", layer("one.wav"))) == RKAU_OK);
    context.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(context.play() == RKAU_OK);
    CHECK(rakit::test::peak(context.late_frame()) == 0.0F);
    rkau_bus_id master = 0;
    REQUIRE(rkau_bus_find(context.get(), "master", 6, &master) == RKAU_OK);
    REQUIRE(rkau_bus_stop_all(context.get(), master, 0.0F) == RKAU_OK);
    REQUIRE(context.play() == RKAU_OK);
    context.settle();
    CHECK(context.render(1000).back() == 0.25F);
}

TEST_CASE("a play of the section that plays does nothing") {
    MusicContext context;
    context.add("ramp.wav", ramp_wav(section_length));
    REQUIRE(context.load(piece("fight") + section("fight", "calm", layer("ramp.wav"))) == RKAU_OK);
    std::vector<float> samples;
    for (int count = 0; count < 100; ++count) {
        // By its place, and by its name.
        REQUIRE(context.play(count % 2 == 0 ? "" : "calm") == RKAU_OK);
        context.update();
        const std::vector<float> block = context.render(480);
        samples.insert(samples.end(), block.begin(), block.end());
    }
    CHECK(max_difference(samples, looped_ramp(samples.size(), section_length, 1.0F)) < tolerance);
}

TEST_CASE("another section follows the one that plays, which fades out") {
    MusicContext context;
    context.add("one.wav", constant_wav(0.25, section_length));
    context.add("ramp.wav", ramp_wav(section_length));
    REQUIRE(context.load(piece("fight") + section("fight", "calm", layer("one.wav")) +
                         section("fight", "battle", layer("ramp.wav"))) == RKAU_OK);
    REQUIRE(context.play() == RKAU_OK);
    context.update();
    static_cast<void>(context.render(1000));
    REQUIRE(context.play("battle") == RKAU_OK);
    context.update();
    const std::vector<float> change = context.render(4800);
    // The fade starts with the first frame of the new section.
    CHECK(change.front() < 0.25F + ramp_at(0));
    CHECK(std::abs(change.front() - 0.25F - ramp_at(0)) < 0.0001F);
    CHECK(largest_step(change) < 0.0002F);
    // The fade takes 0.4 seconds.
    static_cast<void>(context.render(19200));
    CHECK(max_difference(context.render(100), ramp_from(0, 100)) < tolerance);
}

TEST_CASE("the fade of the old section starts with the new section, in one update") {
    MusicContext context;
    context.add("one.wav", constant_wav(0.25, section_length));
    context.add("two.wav", constant_wav(0.5, section_length));
    context.start(piece("fight") + section("fight", "calm", layer("one.wav")) +
                  section("fight", "battle", layer("two.wav")));
    static_cast<void>(context.render(480));
    REQUIRE(context.play("battle") == RKAU_OK);
    context.update();
    // 0.4 seconds with no update of the game.
    std::vector<float> block(std::size_t{19200} * 2);
    REQUIRE(rkau_context_render(context.get(), block.data(), 19200) == RKAU_OK);
    CHECK(block.front() > 0.7F);
    CHECK(std::abs(block.back() - 0.5F) < 0.0001F);
}

TEST_CASE("the last play wins while the files of another section are not ready") {
    MusicContext context;
    context.add("one.wav", constant_wav(0.25, section_length));
    context.add("two.wav", constant_wav(0.5, section_length));
    context.add("ramp.wav", ramp_wav(section_length));
    context.start(piece("fight", load_key("stream")) + section("fight", "calm", layer("one.wav")) +
                  section("fight", "battle", layer("two.wav")) +
                  section("fight", "win", layer("ramp.wav")));
    static_cast<void>(context.render(1000));
    context.host.streams.set_mode(MemoryStreams::Mode::deferred);
    // The old section plays on, and a call for it cancels the other one.
    REQUIRE(context.play("battle") == RKAU_OK);
    CHECK(context.late_frame().back() == 0.25F);
    REQUIRE(context.play("calm") == RKAU_OK);
    CHECK(context.late_frame().back() == 0.25F);
    context.settle();
    CHECK(context.render(4800).back() == 0.25F);
    // Only the section of the last call starts.
    REQUIRE(context.play("battle") == RKAU_OK);
    CHECK(context.late_frame().back() == 0.25F);
    REQUIRE(context.play("win") == RKAU_OK);
    CHECK(context.late_frame().back() == 0.25F);
    context.settle();
    static_cast<void>(context.render(section_length));
    CHECK(max_difference(context.render(1000), looped_ramp(1000, section_length, 1.0F)) <
          tolerance);
    // The section that never started left the pools.
    std::uint32_t voices = 0;
    CHECK(rkau_debug_get_voices(context.get(), nullptr, 0, &voices) == RKAU_OK);
    CHECK(voices == 1);
}

TEST_CASE("a section that waits ends when a broken one replaces it") {
    MusicContext context;
    context.add("ramp.wav", ramp_wav(section_length));
    context.add("bad.wav", "not a sound");
    REQUIRE(context.load(piece("fight", load_key("stream")) +
                         section("fight", "calm", layer("ramp.wav")) +
                         section("fight", "battle", layer("bad.wav"))) == RKAU_OK);
    context.host.streams.set_mode(MemoryStreams::Mode::deferred);
    REQUIRE(context.play("calm") == RKAU_OK);
    CHECK(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    REQUIRE(context.play("battle") == RKAU_OK);
    context.settle();
    CHECK(rakit::test::peak(context.render(4800)) == 0.0F);
    std::uint32_t voices = 0;
    CHECK(rkau_debug_get_voices(context.get(), nullptr, 0, &voices) == RKAU_OK);
    CHECK(voices == 0);
}

TEST_CASE("a game can call play in each frame while the files are not ready") {
    MusicContext context;
    context.add("ramp.wav", ramp_wav(section_length));
    REQUIRE(context.load(piece("fight", load_key("stream")) +
                         section("fight", "calm", layer("ramp.wav"))) == RKAU_OK);
    const std::size_t opens = context.host.streams.opens();
    context.host.streams.set_mode(MemoryStreams::Mode::deferred);
    for (int count = 0; count < 20; ++count) {
        CHECK(context.play() == RKAU_OK);
        CHECK(rkau_context_update(context.get(), 0.01F) == RKAU_OK);
    }
    CHECK(context.host.streams.opens() == opens + 1);
    context.settle();
    CHECK(max_difference(context.render(1000), looped_ramp(1000, section_length, 1.0F)) <
          tolerance);
}

TEST_CASE("a section whose files are all broken leaves the music as it is") {
    MusicContext context;
    context.add("ramp.wav", ramp_wav(section_length));
    context.add("bad.wav", "not a sound");
    context.start(piece("fight", load_key("stream")) + section("fight", "calm", layer("ramp.wav")) +
                  section("fight", "battle", layer("bad.wav")));
    static_cast<void>(context.render(4800));
    CHECK(context.play("battle") == RKAU_OK);
    static_cast<void>(context.render(4800));
    // The section still plays, so this does not start it again.
    CHECK(context.play("calm") == RKAU_OK);
    static_cast<void>(context.render(4800));
    CHECK(max_difference(context.render(1000), ramp_from(14400, 1000)) < tolerance);
}

TEST_CASE("the music functions check their arguments") {
    MusicContext context;
    context.add("tone.wav", tone_wav(1000.0, 0.5, section_length));
    REQUIRE(context.load(piece("fight") + section("fight", "calm", one_layer) + piece("town") +
                         section("town", "day", one_layer)) == RKAU_OK);
    const rkau_music_id fight = find_music(context.get(), "fight");
    const rkau_music_section_id day =
        find_section(context.get(), find_music(context.get(), "town"), "day");
    CHECK(rkau_music_play(nullptr, fight, 0) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_music_play(context.get(), 0, 0) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_music_play(context.get(), 99, 0) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_music_play(context.get(), fight, 99) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_music_play(context.get(), fight, day) == RKAU_ERROR_NOT_FOUND);
    CHECK(rkau_music_stop(nullptr, 0.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    for (const float fade : {-0.1F, INFINITY, NAN, RKAU_FADE_EVENT}) {
        CHECK(rkau_music_stop(context.get(), fade) == RKAU_ERROR_INVALID_ARGUMENT);
    }
    CHECK(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
}
