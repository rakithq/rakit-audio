// Tests of MP3 files in memory through the C API: their samples, their length,
// their start positions and loops, next to the WAV file that they come from.
#include "global_new_counter.hpp"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "mp3_support.hpp"
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "range_context.hpp"
#include "test_host.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::check_loop;
using rakit::test::check_starts;
using rakit::test::golden_audio;
using rakit::test::golden_bytes;
using rakit::test::load_key;
using rakit::test::loop_settings;
using rakit::test::max_difference;
using rakit::test::mp3_frames;
using rakit::test::mp3_packet;
using rakit::test::MusicContext;
using rakit::test::no_change;
using rakit::test::peak;
using rakit::test::play_mp3;
using rakit::test::played_part;
using rakit::test::PlayedLoop;
using rakit::test::range_tolerance;
using rakit::test::RangeContext;
using rakit::test::TestContext;
using rakit::test::TestHost;
using rakit::test::WavAudio;
using rakit::test::without_mp3_header;

namespace {

constexpr std::array<std::string_view, 2> memory_modes{"decoded", "compressed"};

// The fixtures from the WAV file of the loop points, with one bit rate, with a
// variable one, and with a checksum in each frame.
constexpr std::string_view music_wav = "input_intro_loop_stereo.wav";
constexpr std::array<std::string_view, 3> music_files{
    "input_mp3_intro_loop_cbr.mp3",
    "input_mp3_intro_loop_vbr.mp3",
    "input_mp3_intro_loop_crc.mp3",
};
constexpr std::size_t music_frames = 36000;
constexpr PlayedLoop music_loop{.start = 9000, .end = 33000};
// The frames around a jump of the tone of the WAV file, where an encoder
// changes the sound.
constexpr std::size_t jump_margin = 1500;

std::string load_line(std::string_view mode) {
    return "load = '" + std::string(mode) + "'";
}

std::vector<float> play_file(const std::string& bytes) {
    return play_mp3(bytes, "compressed");
}

// The mean square of the difference of two plays, `shift` frames apart, in the
// frames from `first` on.
double shifted_error(std::span<const float> played, std::span<const float> wanted,
                     std::size_t first, std::size_t frames, std::ptrdiff_t shift) {
    double sum = 0.0;
    for (std::size_t index = first * 2; index < (first + frames) * 2; ++index) {
        const auto other =
            static_cast<std::size_t>(static_cast<std::ptrdiff_t>(index) + (shift * 2));
        const double difference =
            static_cast<double>(played[other]) - static_cast<double>(wanted[index]);
        sum += difference * difference;
    }
    return sum / static_cast<double>(frames * 2);
}

// The frames that `played` is behind `wanted`, by the shift that fits best.
std::ptrdiff_t delay_of(std::span<const float> played, std::span<const float> wanted,
                        std::size_t first, std::size_t frames) {
    constexpr std::ptrdiff_t most = 40;
    std::ptrdiff_t best = -most;
    double least = shifted_error(played, wanted, first, frames, best);
    for (std::ptrdiff_t shift = -most + 1; shift <= most; ++shift) {
        const double error = shifted_error(played, wanted, first, frames, shift);
        if (error < least) {
            least = error;
            best = shift;
        }
    }
    return best;
}

// Checks that `played` has the same sound as `wanted` at the same frames, from
// `first` on: the best shift is 0, and the difference is small.
void check_same_place(std::span<const float> played, std::span<const float> wanted,
                      std::size_t first, std::size_t frames) {
    CHECK(delay_of(played, wanted, first, frames) == 0);
    CHECK(max_difference(played.subspan(first * 2, frames * 2),
                         wanted.subspan(first * 2, frames * 2)) < 0.01F);
}

// The first `frames` frames of a play of the event "sound".
std::vector<float> play_range(std::string_view name, std::string_view settings,
                              std::size_t frames) {
    const RangeContext range(std::string(name), golden_bytes(name), settings);
    CHECK(range.ok());
    range.play_at(0.0);
    return range.render(frames);
}

} // namespace

TEST_CASE("an MP3 file plays the samples of another decoder") {
    struct Reference {
        std::string_view input;
        std::string_view decoded;
        std::uint32_t sample_rate;
    };
    // MPEG 1 in stereo with a tag before the audio, and MPEG 2 in mono.
    for (const Reference& file : {
             Reference{
                 .input = "input_mp3_chord_stereo.mp3",
                 .decoded = "mp3_chord_stereo_decoded.wav",
                 .sample_rate = 44100,
             },
             Reference{
                 .input = "input_mp3_tone_mono.mp3",
                 .decoded = "mp3_tone_mono_decoded.wav",
                 .sample_rate = 22050,
             },
         }) {
        const WavAudio decoded = golden_audio(file.decoded);
        const std::size_t frames = decoded.frame_count();
        REQUIRE(frames > 0);
        std::vector<float> wanted;
        for (std::size_t frame = 0; frame < frames; ++frame) {
            wanted.push_back(decoded.samples[frame * decoded.channel_count]);
            wanted.push_back(decoded.samples[((frame + 1) * decoded.channel_count) - 1]);
        }
        // Silence after the last frame.
        wanted.resize(wanted.size() + 1000);
        for (const std::string_view mode : memory_modes) {
            const RangeContext range(
                "sound.mp3", golden_bytes(file.input), load_line(mode),
                [&](rkau_context_desc& desc) { desc.sample_rate = file.sample_rate; }, no_change);
            REQUIRE(range.ok());
            range.play_at(0.0);
            CHECK(max_difference(range.render(frames + 500), wanted) < 2e-5F);
        }
    }
}

TEST_CASE("an MP3 file has the frames of its source, at the same places") {
    const std::vector<float> wav = play_range(music_wav, "", music_frames);
    for (const std::string_view name : music_files) {
        for (const std::string_view mode : memory_modes) {
            const std::vector<float> played = play_mp3(golden_bytes(name), mode);
            REQUIRE(played.size() == music_frames * 2);
            check_same_place(played, wav, jump_margin, music_loop.start - (2 * jump_margin));
            check_same_place(played, wav, music_loop.start + jump_margin,
                             music_loop.end - music_loop.start - (2 * jump_margin));
        }
    }
}

TEST_CASE("an MP3 file with no header plays with the silence of its encoder") {
    const std::string bytes = golden_bytes("input_mp3_intro_loop_cbr.mp3");
    const std::vector<float> whole = play_file(bytes);
    const std::vector<float> plain = play_file(without_mp3_header(bytes));
    // 576 frames from the encoder and 529 from the decoder.
    constexpr std::size_t silence = 1105;
    REQUIRE(plain.size() == (mp3_frames(bytes).size() - 1) * mp3_packet * 2);
    CHECK(max_difference(std::span(plain).subspan(silence * 2, whole.size()), whole) == 0.0F);
    // MPEG 2.5.
    const RangeContext range("sweep.mp3", golden_bytes("input_mp3_sweep_mono.mp3"),
                             "load = 'compressed'");
    REQUIRE(range.ok());
    range.play_at(0.0);
    CHECK(peak(range.render(48000)) > 0.3F);
}

TEST_CASE("the header frame of an MP3 file makes no sound, with each kind of header") {
    const std::string bytes = golden_bytes("input_mp3_intro_loop_cbr.mp3");
    const std::vector<float> plain = play_file(without_mp3_header(bytes));
    const std::vector<float> whole = play_file(bytes);
    // The part of the LAME encoder is missing: nothing tells the silence.
    std::string no_lame = bytes;
    no_lame.replace(no_lame.find("LAME"), 9, 9, '\0');
    CHECK(max_difference(play_file(no_lame), plain) == 0.0F);
    // A VBRI header.
    std::string vbri = bytes;
    vbri.replace(4, mp3_frames(bytes)[0].size - 4, mp3_frames(bytes)[0].size - 4, '\0');
    vbri.replace(36, 4, "VBRI");
    CHECK(max_difference(play_file(vbri), plain) == 0.0F);
    // More silence than the file has.
    const std::string silent = without_mp3_header(bytes).substr(0, std::size_t{384} * 2);
    std::string header = bytes.substr(0, mp3_frames(bytes)[0].size);
    header[header.find("LAME") + 21] = '\xFF';
    header[47] = '\2';
    CHECK(play_file(header + silent).size() == mp3_packet * 2 * 2);
    // Silence that leaves 10 frames of the 2304, and one that leaves 100: 576 at
    // the start, 1718 and 1628 at the end.
    const std::size_t place = header.find("LAME") + 21;
    header.replace(place, 3, "\x24\x06\xB6");
    CHECK(play_file(header + silent).size() == mp3_packet * 2 * 2);
    header.replace(place, 3, "\x24\x06\x5C");
    CHECK(play_file(header + silent).size() == std::size_t{100} * 2);
    CHECK(whole.size() == music_frames * 2);
}

TEST_CASE("the header of an MP3 file can count the checksum or not") {
    // LAME writes its header at the same place with and without a checksum. A
    // checksum moves all other bytes of the frame, so some encoders move the
    // header too.
    const std::string bytes = golden_bytes("input_mp3_intro_loop_crc.mp3");
    std::string moved = bytes;
    const std::size_t size = mp3_frames(bytes)[0].size;
    REQUIRE(bytes.substr(36, 4) == "Info");
    moved.replace(36, size - 36, std::string(2, '\0') + bytes.substr(36, size - 38));
    CHECK(max_difference(play_file(moved), play_file(bytes)) == 0.0F);
}

TEST_CASE("start position: an MP3 file starts at the exact frame in each load mode") {
    const std::vector<std::size_t> starts{1, 46, 47, 48, 700, 1199, 9001, 20000, 34900, 35999};
    for (const std::string_view name : music_files) {
        for (const std::string_view mode : memory_modes) {
            check_starts(RangeContext("music.mp3", golden_bytes(name), load_line(mode)), starts,
                         music_frames);
        }
    }
}

TEST_CASE("start position: an MP3 file of MPEG 2 and 2.5 starts at the exact frame") {
    struct Slow {
        std::string_view input;
        std::uint32_t sample_rate;
        std::size_t frames;
    };
    for (const Slow& file : {
             Slow{.input = "input_mp3_tone_mono.mp3", .sample_rate = 22050, .frames = 6615},
             // 31 frames of 576 samples.
             Slow{.input = "input_mp3_sweep_mono.mp3", .sample_rate = 11025, .frames = 17856},
         }) {
        const RangeContext range(
            "sound.mp3", golden_bytes(file.input), "load = 'compressed'",
            [&](rkau_context_desc& desc) { desc.sample_rate = file.sample_rate; }, no_change);
        REQUIRE(range.ok());
        const std::vector<float> whole = range.whole(file.frames);
        CHECK(peak(std::span(whole).last(std::size_t{1500} * 2)) > 0.0F);
        for (std::size_t start = 5; start + 2000 < file.frames; start += 577) {
            const rkau_instance instance =
                range.play_at(static_cast<double>(start) / static_cast<double>(file.sample_rate));
            // The fade in has 5 ms, which are fewer frames here.
            const std::vector<float> played = range.render(1500);
            const std::vector<float> wanted = played_part(whole, start, 1500);
            CHECK(max_difference(std::span(played).subspan(480), std::span(wanted).subspan(480)) <
                  range_tolerance);
            CHECK(rkau_instance_stop(range.context, instance, 0.0F) == RKAU_OK);
            range.update();
            static_cast<void>(range.render(1));
        }
    }
}

TEST_CASE("loop points: an MP3 file loops at the exact frames in each load mode") {
    for (const std::string_view name : music_files) {
        for (const std::string_view mode : memory_modes) {
            for (const PlayedLoop& loop : {
                     music_loop,
                     PlayedLoop{.start = 0, .end = music_frames},
                     PlayedLoop{.start = 20001, .end = 27777},
                 }) {
                check_loop(RangeContext("music.mp3", golden_bytes(name), loop_settings(mode, loop)),
                           loop, music_frames);
            }
        }
    }
}

TEST_CASE("a looped MP3 file stays on the same frames as the WAV file") {
    constexpr std::size_t passes = 20;
    constexpr std::size_t length = music_loop.end - music_loop.start;
    constexpr std::size_t frames = music_loop.start + (passes * length);
    const std::vector<float> wav =
        play_range(music_wav, loop_settings("compressed", music_loop), frames);
    for (const std::string_view name : music_files) {
        for (const std::string_view mode : memory_modes) {
            const std::vector<float> played =
                play_range(name, loop_settings(mode, music_loop), frames);
            for (const std::size_t pass : {std::size_t{0}, std::size_t{1}, passes - 1}) {
                check_same_place(played, wav, music_loop.start + (pass * length) + jump_margin,
                                 length - (2 * jump_margin));
            }
        }
    }
}

TEST_CASE("a looped MP3 file has no gap at its loop point") {
    const std::vector<float> wav =
        play_range(music_wav, loop_settings("compressed", music_loop), 60000);
    for (const std::string_view name : music_files) {
        const std::vector<float> played =
            play_range(name, loop_settings("compressed", music_loop), 60000);
        // The tone goes on over the jump. An encoder changes the sound around the
        // places where the tone of the WAV file changes, and both ends of the
        // loop are such places.
        const std::size_t first = (music_loop.end - 1000) * 2;
        CHECK(max_difference(std::span(played).subspan(first, 4000),
                             std::span(wav).subspan(first, 4000)) < 0.15F);
    }
}

TEST_CASE("an MP3 file leaves its loop at the same frame in each load mode") {
    const auto play = [](std::string_view mode, std::string_view exit) {
        const RangeContext range("music.mp3", golden_bytes("input_mp3_intro_loop_vbr.mp3"),
                                 loop_settings(mode, music_loop) + "\nloop_exit = '" +
                                     std::string(exit) + "'");
        CHECK(range.ok());
        const rkau_instance instance = range.play_at(0.0);
        // In the second pass.
        std::vector<float> samples = range.render(40000);
        CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
        range.update();
        const std::vector<float> rest = range.render(30000);
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        samples.insert(samples.end(), rest.begin(), rest.end());
        return samples;
    };
    for (const std::string_view exit : {"pass_end", "now"}) {
        CHECK(max_difference(play("compressed", exit), play("decoded", exit)) < range_tolerance);
    }
}

TEST_CASE("an MP3 file plays at another pitch the same in each load mode") {
    const std::string settings = "\nloop = true\nloop_start = 9000\nloop_end = 30001\n"
                                 "pitch_semitones = 7";
    const auto play = [&](std::string_view mode) {
        return play_range("input_mp3_intro_loop_cbr.mp3", load_line(mode) + settings, 60000);
    };
    CHECK(max_difference(play("compressed"), play("decoded")) < range_tolerance);
}

TEST_CASE("an MP3 layer of the music stays on the same frames as the WAV file") {
    // 3 bars of 7200 frames, which is not the length of the file.
    const auto play = [](std::string_view name, std::string_view mode, std::size_t frames) {
        MusicContext context;
        context.add("music", golden_bytes(name));
        context.start("[music.fight]\nbpm = 400\nbeats_per_bar = 1\n" + load_key(mode) +
                      "[music.fight.sections.calm]\nbars = 3\nlayers = [{ sound = 'music' }]\n");
        return context.render(frames);
    };
    constexpr std::size_t length = 21600;
    constexpr std::size_t frames = length * 6;
    const auto both_sides = [](const std::vector<float>& left) {
        std::vector<float> samples;
        for (const float sample : left) {
            samples.insert(samples.end(), {sample, sample});
        }
        return samples;
    };
    const std::vector<float> wav = both_sides(play(music_wav, "compressed", frames));
    for (const std::string_view name : music_files) {
        const std::vector<float> decoded = play(name, "decoded", frames);
        CHECK(max_difference(play(name, "compressed", frames), decoded) < 1e-5F);
        const std::vector<float> played = both_sides(decoded);
        for (std::size_t pass = 0; pass < 6; ++pass) {
            check_same_place(played, wav, (pass * length) + music_loop.start + jump_margin, 8000);
        }
    }
}

TEST_CASE("an MP3 file in memory uses a decoder, and a decoded one does not") {
    TestHost host;
    host.files.add("events.toml",
                   "[events.a]\nsounds = ['a.mp3']\nloop = true\n"
                   "[events.b]\nsounds = ['a.mp3']\nloop = true\nload = 'decoded'\n");
    host.files.add("a.mp3", golden_bytes("input_mp3_intro_loop_cbr.mp3"));
    rkau_context_desc desc = host.context_desc();
    desc.max_decoders = 1;
    const TestContext context(desc);
    REQUIRE(context.ok());
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    // The compressed mode keeps the file of the host.
    CHECK(host.files.live_files() == 1);
    const auto play = [&](std::string_view name) {
        rkau_event_id event = 0;
        rkau_instance instance = 0;
        CHECK(rkau_event_find(context.get(), name.data(), name.size(), &event) == RKAU_OK);
        CHECK(rkau_event_play(context.get(), event, &instance) == RKAU_OK);
        CHECK(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
        std::vector<float> samples(512);
        CHECK(rkau_context_render(context.get(), samples.data(), 256) == RKAU_OK);
        rkau_instance_state state = RKAU_INSTANCE_STATE_ENDED;
        CHECK(rkau_instance_get_state(context.get(), instance, &state) == RKAU_OK);
        return state;
    };
    CHECK(play("b") == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(play("a") == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(play("a") == RKAU_INSTANCE_STATE_VIRTUAL);
    CHECK(play("b") == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("an MP3 file whose decoder does not fit in a decoder slot gives a warning") {
    TestHost host;
    host.files.add("events.toml", "[events.a]\nsounds = ['a.mp3']\n"
                                  "[events.b]\nsounds = ['a.mp3']\nload = 'decoded'\n");
    host.files.add("a.mp3", golden_bytes("input_mp3_tone_mono.mp3"));
    rkau_context_desc desc = host.context_desc();
    desc.decoder_memory_size = 8192;
    const TestContext context(desc);
    REQUIRE(context.ok());
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    // The decoded mode needs no slot.
    CHECK(host.diagnostics.text() ==
          "warning events.toml:2:11 cannot use the sound file 'a.mp3': the sound needs more "
          "decoder memory than decoder_memory_size gives\n");
    CHECK(host.files.live_files() == 0);
}

TEST_CASE("render allocates no memory while MP3 files play and loop") {
    TestHost host;
    host.files.add("events.toml", "[events.a]\nsounds = ['a.mp3']\nloop = true\n"
                                  "loop_start = 9000\nloop_end = 33000\n"
                                  "[events.b]\nsounds = ['b.mp3']\nloop = true\n");
    host.files.add("a.mp3", golden_bytes("input_mp3_intro_loop_vbr.mp3"));
    host.files.add("b.mp3", golden_bytes("input_mp3_tone_mono.mp3"));
    const TestContext context(host);
    REQUIRE(context.ok());
    REQUIRE(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    for (const std::string_view name : {"a", "b"}) {
        rkau_event_id event = 0;
        CHECK(rkau_event_find(context.get(), name.data(), name.size(), &event) == RKAU_OK);
        CHECK(rkau_event_play(context.get(), event, nullptr) == RKAU_OK);
    }
    REQUIRE(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    std::vector<float> block(std::size_t{4800} * 2);
    const std::size_t host_before = host.allocator.total_allocations();
    const std::size_t new_before = rakit::test::global_new_calls();
    for (int call = 0; call < 25; ++call) {
        CHECK(rkau_context_render(context.get(), block.data(), 4800) == RKAU_OK);
    }
    CHECK(host.allocator.total_allocations() == host_before);
    CHECK(rakit::test::global_new_calls() == new_before);
    CHECK(peak(block) > 0.1F);
}

TEST_CASE("an MP3 load that runs out of memory gives back each host file and changes nothing") {
    for (std::size_t allowed = 0;; ++allowed) {
        TestHost host;
        host.files.add("events.toml", "[events.a]\nsounds = ['a.mp3']\n"
                                      "[events.b]\nsounds = ['b.mp3']\nload = 'decoded'\n");
        host.files.add("a.mp3", golden_bytes("input_mp3_intro_loop_vbr.mp3"));
        host.files.add("b.mp3", golden_bytes("input_mp3_tone_mono.mp3"));
        const TestContext context(host);
        REQUIRE(context.ok());
        host.allocator.fail_after(allowed);
        const rkau_result result = rkau_event_file_load(context.get(), "events.toml", 11);
        host.allocator.fail_after(1000000);
        CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_TEMPORARY) == 0);
        if (result == RKAU_OK) {
            CHECK(host.files.live_files() == 1);
            break;
        }
        CHECK(result == RKAU_ERROR_OUT_OF_MEMORY);
        CHECK(host.files.live_files() == 0);
        CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_SOUND) == 0);
    }
}

TEST_CASE("an MP3 file as a stream gives a warning at its play and plays nothing") {
    const std::string bytes = golden_bytes("input_mp3_intro_loop_cbr.mp3");
    // With and without a tag, which can be larger than the blocks of a stream.
    for (const std::string& file : {bytes, rakit::test::id3v2_tag(2000000) + bytes}) {
        const RangeContext range("music.mp3", file, "load = 'stream'\nloop = true");
        REQUIRE(range.ok());
        CHECK(range.host.diagnostics.text().empty());
        const rkau_instance instance = range.play_at(0.0);
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(range.host.diagnostics.text() ==
              "warning music.mp3:0:0 an MP3 file cannot play as a stream; use the load mode "
              "'compressed' or 'decoded'\n");
        CHECK(peak(range.render(4800)) == 0.0F);
        CHECK(range.host.streams.open_streams() == 0);
    }
}

TEST_CASE("an MP3 file that changed plays its new version") {
    MusicContext context;
    context.add("a.mp3", golden_bytes("input_mp3_intro_loop_cbr.mp3"));
    REQUIRE(context.load("[events.a]\nsounds = ['a.mp3']\nloop = true\n") == RKAU_OK);
    static_cast<void>(context.play_event("a"));
    context.update();
    CHECK(peak(context.render(4800)) > 0.2F);
    REQUIRE(context.change("a.mp3", golden_bytes("input_mp3_tone_mono.mp3")) == RKAU_OK);
    context.update();
    static_cast<void>(context.play_event("a"));
    context.update();
    CHECK(peak(context.render(4800)) > 0.2F);
    CHECK(context.host.diagnostics.text().empty());
}
