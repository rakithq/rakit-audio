// Tests of MP3 files with tags, with damage, and of files that only look like
// MP3 files, through the C API.
#include "golden_audio.hpp"
#include "mp3_support.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "range_context.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::ape_tag;
using rakit::test::golden_bytes;
using rakit::test::id3v1_tag;
using rakit::test::id3v2_tag;
using rakit::test::id3v2_tag_with_footer;
using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::mp3_frames;
using rakit::test::mp3_packet;
using rakit::test::Mp3FramePlace;
using rakit::test::no_change;
using rakit::test::peak;
using rakit::test::play_mp3;
using rakit::test::played_part;
using rakit::test::RangeContext;
using rakit::test::small_blocks;
using rakit::test::TestContext;
using rakit::test::TestHost;
using rakit::test::without_mp3_header;

namespace {

// The music of the loop tests, whose header tells the silence of its encoder.
std::string music() {
    return golden_bytes("input_mp3_intro_loop_cbr.mp3");
}
// The same with no such header: 33 frames of 384 bytes.
std::string plain_music() {
    return without_mp3_header(music());
}

// All frames that `bytes` play from the start, the same in both load modes of a
// file in memory.
std::vector<float> play_in_memory(const std::string& bytes) {
    std::vector<float> decoded = play_mp3(bytes, "decoded");
    CHECK(max_difference(play_mp3(bytes, "compressed"), decoded) < 1e-6F);
    return decoded;
}

// The first `frames` frames that `bytes` play as a stream, whose blocks do not
// have the whole file and need an update each. The stream must end in them.
std::vector<float> play_stream(const std::string& bytes, std::size_t frames) {
    RangeContext range("sound.mp3", bytes, "load = 'stream'", small_blocks, no_change);
    CHECK(range.ok());
    range.host.streams.set_mode(MemoryStreams::Mode::deferred);
    const rkau_instance instance = range.play_at(0.0);
    std::vector<float> samples = range.render(frames);
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(range.host.streams.errors() == 0);
    CHECK(range.host.diagnostics.text().empty());
    return samples;
}

// All frames that `bytes` play from the start, the same in each load mode.
std::vector<float> play_file(const std::string& bytes) {
    std::vector<float> decoded = play_in_memory(bytes);
    const std::size_t frames = (decoded.size() / 2) + 512;
    CHECK(max_difference(play_stream(bytes, frames), played_part(decoded, 0, frames)) < 1e-6F);
    return decoded;
}

// Checks a play `played` of a file that lost `lost` of its MP3 frames from the frame
// `damaged` on: the start and the end are as before, and there is no silence for
// the missing part. Up to 2 more frames need bytes of a lost one.
void check_damage(const std::vector<float>& played, std::size_t damaged, std::size_t lost) {
    constexpr std::size_t most_more = 2;
    const std::vector<float> whole = play_file(plain_music());
    CHECK(played.size() <= whole.size() - (lost * mp3_packet * 2));
    CHECK(played.size() >= whole.size() - ((lost + most_more) * mp3_packet * 2));
    CHECK(played.size() % (mp3_packet * 2) == 0);
    const std::size_t before = damaged * mp3_packet * 2;
    REQUIRE(played.size() > before);
    CHECK(max_difference(std::span(played).first(before), std::span(whole).first(before)) < 1e-6F);
    // One frame is damaged also when none is lost, and the sound of the last
    // damaged frame goes on in the next one.
    const std::size_t good = damaged + std::max<std::size_t>(lost, 1) + most_more + 1;
    const std::size_t after = whole.size() - (good * mp3_packet * 2);
    REQUIRE(played.size() > after);
    CHECK(max_difference(std::span(played).last(after), std::span(whole).last(after)) < 1e-6F);
}

// The warnings of a load of the file `bytes`, which plays nothing.
std::string load_warning(const std::string& bytes, std::string_view mode = "compressed") {
    TestHost host;
    host.files.add("events.toml",
                   "[events.a]\nsounds = ['bad.mp3']\nload = '" + std::string(mode) + "'\n");
    host.files.add("bad.mp3", bytes);
    const TestContext context(host);
    CHECK(context.ok());
    CHECK(rkau_event_file_load(context.get(), "events.toml", 11) == RKAU_OK);
    CHECK(host.files.live_files() == 0);
    rkau_event_id event = 0;
    CHECK(rkau_event_find(context.get(), "a", 1, &event) == RKAU_OK);
    CHECK(rkau_event_play(context.get(), event, nullptr) == RKAU_OK);
    CHECK(rkau_context_update(context.get(), 0.0F) == RKAU_OK);
    std::vector<float> samples(1024);
    CHECK(rkau_context_render(context.get(), samples.data(), 512) == RKAU_OK);
    CHECK(peak(samples) == 0.0F);
    return host.diagnostics.text();
}

} // namespace

TEST_CASE("the tags of an MP3 file make no sound, at each size") {
    const std::string bytes = music();
    const std::vector<float> plain = play_file(bytes);
    CHECK(plain.size() == std::size_t{36000} * 2);
    // A cover picture of more than 1 MB.
    const std::string picture = id3v2_tag(1500000);
    std::string two_tags = id3v2_tag(500);
    two_tags += picture;
    for (const std::string& file : {
             picture + bytes,
             id3v2_tag(0) + bytes,
             id3v2_tag_with_footer(3000) + bytes,
             two_tags + bytes,
             ape_tag(700) + bytes,
             bytes + id3v1_tag(),
             bytes + ape_tag(900),
             bytes + ape_tag(900) + id3v1_tag(),
             picture + bytes + ape_tag(0) + id3v1_tag(),
         }) {
        CHECK(max_difference(play_file(file), plain) == 0.0F);
    }
}

TEST_CASE("an MP3 file whose tag tells a wrong size still plays") {
    const std::string bytes = music();
    const std::vector<float> plain = play_file(bytes);
    // Too small, too large for the tag, and too large for the file.
    for (const std::size_t told : {std::size_t{100}, std::size_t{9000}, std::size_t{100000000}}) {
        CHECK(max_difference(play_file(id3v2_tag(5000, told) + bytes), plain) == 0.0F);
    }
    // A size with a bit that no size has.
    std::string broken = id3v2_tag(5000);
    broken[7] = '\xFF';
    CHECK(max_difference(play_file(broken + bytes), plain) == 0.0F);
    // An APE tag at the end that is larger than the file.
    std::string large = ape_tag(900);
    large[large.size() - 18] = '\x7F';
    CHECK(max_difference(play_in_memory(bytes + large), plain) == 0.0F);
    // The bytes of the file do not fit its header, so a stream does not know where
    // the silence of the encoder at the end starts: it plays it.
    const std::size_t frames = plain.size() / 2;
    std::vector<float> played = play_stream(bytes + large, frames + (2 * mp3_packet));
    played.resize(plain.size());
    CHECK(max_difference(played, plain) < 1e-6F);
}

TEST_CASE("an MP3 file with missing bytes in the middle plays to its end") {
    const std::string bytes = plain_music();
    const std::vector<Mp3FramePlace> frames = mp3_frames(bytes);
    // A part of one frame, a whole frame, and the end of one with the start of
    // the next.
    std::string cut = bytes;
    cut.erase(frames[15].offset + 100, 50);
    check_damage(play_file(cut), 15, 1);
    cut = bytes;
    cut.erase(frames[15].offset, frames[15].size);
    check_damage(play_file(cut), 15, 1);
    cut = bytes;
    cut.erase(frames[15].offset + 200, 300);
    check_damage(play_file(cut), 15, 2);
}

TEST_CASE("an MP3 file with changed bytes in the middle plays to its end") {
    const std::string bytes = plain_music();
    const std::vector<Mp3FramePlace> frames = mp3_frames(bytes);
    std::string changed = bytes;
    // The header of a frame.
    changed.replace(frames[15].offset, 4, 4, '\0');
    // The frame before it has no header after it, but its bytes are right.
    check_damage(play_file(changed), 15, 1);
    // All bytes of 3 frames.
    changed = bytes;
    changed.replace(frames[15].offset, frames[15].size * 3, frames[15].size * 3, '\x5A');
    check_damage(play_file(changed), 15, 3);
    // The sound of a frame: its place stays.
    changed = bytes;
    changed.replace(frames[15].offset + 40, 300, 300, '\x5A');
    check_damage(play_file(changed), 15, 0);
}

TEST_CASE("an MP3 file with other bytes between two frames plays all its frames") {
    const std::string bytes = plain_music();
    const std::vector<Mp3FramePlace> frames = mp3_frames(bytes);
    const auto with_bytes = [&](std::size_t size) {
        std::string file = bytes;
        file.insert(frames[15].offset, std::string(size, '\xFF'));
        return file;
    };
    check_damage(play_file(with_bytes(1)), 15, 0);
    check_damage(play_file(with_bytes(700)), 15, 0);
    const std::string file = with_bytes(100000);
    const std::vector<float> decoded = play_in_memory(file);
    check_damage(decoded, 15, 0);
    // A stream reads these bytes in the time of the sound: silence comes for them,
    // and then the frames after them.
    std::vector<float> played = play_stream(file, 96000);
    const auto is_sound = [](float sample) { return sample != 0.0F; };
    const auto last = std::ranges::find_if(played.rbegin(), played.rend(), is_sound);
    played.erase(last.base(), played.end());
    CHECK(played.size() > decoded.size());
    constexpr std::size_t after = 12 * mp3_packet * 2;
    REQUIRE(played.size() > after);
    const auto end = std::ranges::find_if(decoded.rbegin(), decoded.rend(), is_sound);
    CHECK(max_difference(std::span(played).last(after),
                         std::span(decoded.data(), &*end + 1).last(after)) < 1e-6F);
}

TEST_CASE("a frame with another sample rate or channel count is damage") {
    const std::string bytes = plain_music();
    const std::vector<Mp3FramePlace> frames = mp3_frames(bytes);
    // Two frames of another file: mono, at 22,050 Hz.
    std::string file = bytes;
    file.insert(frames[15].offset, golden_bytes("input_mp3_tone_mono.mp3").substr(209, 200));
    check_damage(play_file(file), 15, 0);
    // One frame that tells mono.
    file = bytes;
    file[frames[15].offset + 3] = '\xC4';
    check_damage(play_file(file), 15, 1);
    // Right frames of silence, only in mono, and in stereo at 44,100 Hz.
    for (const std::string_view header : {"\xFF\xFB\x94\xC4", "\xFF\xFB\x90\x64"}) {
        std::string silence;
        for (int count = 0; count < 4; ++count) {
            silence += header;
            // 384 bytes, and 417 at 44,100 Hz.
            silence.append(header[2] == '\x94' ? 380 : 413, '\0');
        }
        file = bytes;
        file.insert(frames[15].offset, silence);
        check_damage(play_file(file), 15, 0);
    }
}

TEST_CASE("frames of an MP3 file can have another stereo mode and bit rate") {
    // Each second frame tells plain stereo.
    std::string bytes = music();
    const std::vector<Mp3FramePlace> frames = mp3_frames(bytes);
    for (std::size_t index = 2; index < frames.size(); index += 2) {
        char& mode = bytes[frames[index].offset + 3];
        mode = static_cast<char>(static_cast<unsigned char>(mode) & 0x0FU);
    }
    CHECK(play_file(bytes).size() == std::size_t{36000} * 2);
    // The frames of the file with a variable bit rate have many sizes.
    const std::string variable = golden_bytes("input_mp3_intro_loop_vbr.mp3");
    const std::vector<Mp3FramePlace> sizes = mp3_frames(variable);
    CHECK(sizes[1].size != sizes[2].size);
    CHECK(play_file(variable).size() == std::size_t{36000} * 2);
}

TEST_CASE("an MP3 file that ends in the middle of a frame plays its whole frames") {
    const std::string bytes = music();
    const std::vector<Mp3FramePlace> frames = mp3_frames(bytes);
    const std::vector<float> whole = play_file(bytes);
    for (const std::size_t rest : {std::size_t{1}, std::size_t{4}, std::size_t{200}}) {
        // The header and 19 frames.
        const std::string cut = bytes.substr(0, frames[20].offset + rest);
        const std::vector<float> played = play_file(cut);
        // The silence at the start is known, and there is none at the end.
        CHECK(played.size() == ((19 * mp3_packet) - 1105) * 2);
        CHECK(max_difference(played, std::span(whole).first(played.size())) < 1e-6F);
        CHECK(play_file(cut + id3v1_tag()).size() == played.size());
        // This tag is longer than the missing part of the frame.
        CHECK(play_file(cut + ape_tag(900)).size() == played.size());
    }
}

TEST_CASE("an MP3 file that starts in the middle of a frame plays") {
    // The frames of a recording that lost its start need bytes that are gone.
    const std::string bytes = golden_bytes("input_mp3_intro_loop_vbr.mp3");
    const std::vector<Mp3FramePlace> frames = mp3_frames(bytes);
    const std::vector<float> played = play_file(bytes.substr(frames[10].offset + 7));
    CHECK(played.size() >= std::size_t{18} * mp3_packet * 2);
    CHECK(peak(played) > 0.3F);
}

TEST_CASE("a file with no MP3 audio gives a warning that names it") {
    const std::string warning =
        "warning events.toml:2:11 cannot use the sound file 'bad.mp3': the file has no MP3 audio\n";
    const std::string bytes = music();
    for (const std::string_view mode : {"compressed", "decoded"}) {
        CHECK(load_warning(id3v2_tag(3000), mode) == warning);
        CHECK(load_warning("ID3", mode) == warning);
        CHECK(load_warning(id3v2_tag(10, 100000), mode) == warning);
        // Only the header of the encoder.
        CHECK(load_warning(id3v2_tag(10) + bytes.substr(0, 384), mode) == warning);
    }
}

TEST_CASE("bytes that only look like one MP3 frame are no MP3 file") {
    const std::string warning = "warning events.toml:2:11 cannot use the sound file 'bad.mp3': the "
                                "file is not a WAV file\n";
    const std::string frame = plain_music().substr(0, 384);
    CHECK(load_warning(std::string(5000, '\x20') + frame.substr(0, 4) +
                       std::string(5000, '\x20')) == warning);
    CHECK(load_warning(std::string(100000, '\xFF')) == warning);
    CHECK(load_warning("") == warning);
    CHECK(load_warning("\xFF\xFB") == warning);
    CHECK(load_warning(frame.substr(0, 100)) == warning);
    // Layer II frames, and frames that do not tell their bit rate.
    std::string layer_2;
    std::string free_format;
    for (int count = 0; count < 10; ++count) {
        layer_2 += "\xFF\xFD\x94\x64" + std::string(380, '\0');
        free_format += "\xFF\xFB\x04\x64" + std::string(380, '\0');
    }
    CHECK(load_warning(layer_2) == warning);
    CHECK(load_warning(free_format) == warning);
}
