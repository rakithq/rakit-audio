// Tests of MP3 files that play by their path, and of the length of an MP3
// stream, through the C API.
#include "file_context.hpp"
#include "golden_audio.hpp"
#include "golden_wav.hpp"
#include "mp3_support.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"

#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::file_desc;
using rakit::test::FileContext;
using rakit::test::golden_audio;
using rakit::test::golden_bytes;
using rakit::test::id3v1_tag;
using rakit::test::id3v2_tag;
using rakit::test::length_in_memory;
using rakit::test::load_modes;
using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::smallest_blocks;

namespace {

constexpr float tolerance = 1e-4F;

// `bytes` without their first frame, which is the header of the encoder.
std::string without_header(const std::string& bytes) {
    return bytes.substr(bytes.find(bytes.substr(0, 2), 2));
}

// The length of a stream of the file.
FileContext::Length length_of_stream(const std::string& bytes) {
    FileContext files(&smallest_blocks);
    files.add("music.mp3", bytes);
    const rkau_instance instance = files.play(file_desc("music.mp3"));
    files.settle();
    return files.length(instance);
}

} // namespace

TEST_CASE("file play: an MP3 file plays in each load mode") {
    const std::string bytes = golden_bytes("input_mp3_chord_stereo.mp3");
    const std::vector<float> wanted = rakit::test::play_mp3(bytes, "decoded");
    for (const rkau_load_mode mode : load_modes) {
        FileContext files;
        files.add("music.mp3", bytes);
        const rkau_instance instance = files.play(file_desc("music.mp3", mode));
        files.settle();
        CHECK(max_difference(files.render(wanted.size() / 2), wanted) < tolerance);
        static_cast<void>(files.render(512));
        CHECK(files.ended() == std::vector<rkau_instance>{instance});
        CHECK(files.host.diagnostics.text().empty());
    }
}

TEST_CASE("file play: a loop repeats a whole MP3 file, with and without a header") {
    for (const bool header : {true, false}) {
        const std::string file = golden_bytes("input_mp3_long_vbr.mp3");
        const std::string bytes = header ? file : without_header(file);
        const FileContext::Length length = length_in_memory(bytes);
        const auto sound_frames = static_cast<std::size_t>(std::lround(length.seconds * 48000.0));
        std::vector<std::vector<float>> plays;
        for (const rkau_load_mode mode : load_modes) {
            FileContext files(&smallest_blocks);
            files.add("music.mp3", bytes);
            rkau_file_play_desc desc = file_desc("music.mp3", mode);
            desc.loop = 1;
            desc.start_seconds = length.seconds - 0.05;
            files.play(desc);
            files.settle();
            files.settle();
            plays.push_back(files.render(4800 + (sound_frames / 8)));
        }
        CHECK(rakit::test::peak(plays[0]) > 0.0F);
        CHECK(max_difference(plays[1], plays[0]) < tolerance);
        CHECK(max_difference(plays[2], plays[0]) < tolerance);
    }
}

TEST_CASE("length: an MP3 file with an encoder header has an exact length in each load mode") {
    for (const std::string_view name : {"tone_mono", "chord_stereo"}) {
        const std::string prefix = "mp3_" + std::string(name);
        const rakit::test::WavAudio golden = golden_audio(prefix + "_decoded.wav");
        const FileContext::Length wanted{
            .seconds =
                static_cast<double>(golden.frame_count()) / static_cast<double>(golden.sample_rate),
            .kind = RKAU_LENGTH_EXACT,
        };
        for (const rkau_load_mode mode : load_modes) {
            FileContext files;
            files.add("music.mp3", golden_bytes("input_" + prefix + ".mp3"));
            const rkau_instance instance = files.play(file_desc("music.mp3", mode));
            files.settle();
            CHECK(files.length(instance) == wanted);
        }
    }
    for (const std::string_view name : {"input_mp3_long_cbr.mp3", "input_mp3_long_vbr.mp3"}) {
        const std::string bytes = golden_bytes(name);
        // The source of the file has 220500 frames at 44.1 kHz.
        const FileContext::Length wanted{.seconds = 5.0, .kind = RKAU_LENGTH_EXACT};
        CHECK(length_in_memory(bytes) == wanted);
        CHECK(length_of_stream(bytes) == wanted);
        CHECK(length_of_stream(id3v2_tag(20000) + bytes + id3v1_tag()) == wanted);
    }
}

TEST_CASE("length: a short MP3 stream with no header is exact") {
    // The ring has the whole file.
    const std::string bytes =
        without_header(golden_bytes("input_mp3_long_cbr.mp3")).substr(0, 8000);
    const FileContext::Length length = length_of_stream(bytes);
    CHECK(length.kind == RKAU_LENGTH_EXACT);
    CHECK(length == length_in_memory(bytes));
}

TEST_CASE("length: a long MP3 stream with no frame count is an estimate") {
    const std::string cbr = without_header(golden_bytes("input_mp3_long_cbr.mp3"));
    const std::string vbr = without_header(golden_bytes("input_mp3_long_vbr.mp3"));
    const FileContext::Length constant = length_of_stream(cbr);
    CHECK(constant.kind == RKAU_LENGTH_ESTIMATE);
    const double cbr_seconds = length_in_memory(cbr).seconds;
    CHECK(std::abs(constant.seconds - cbr_seconds) < cbr_seconds * 0.01);
    // The tags do not count.
    const FileContext::Length tagged = length_of_stream(id3v2_tag(20000) + cbr + id3v1_tag());
    CHECK(std::abs(tagged.seconds - constant.seconds) < cbr_seconds * 0.01);
    const FileContext::Length variable = length_of_stream(vbr);
    const double vbr_seconds = length_in_memory(vbr).seconds;
    CHECK(variable.kind == RKAU_LENGTH_ESTIMATE);
    CHECK(variable.seconds > vbr_seconds / 3.0);
    CHECK(variable.seconds < vbr_seconds * 3.0);
}

TEST_CASE("length: an MP3 stream that was cut after its header is an estimate") {
    // The header tells the frames of the whole file.
    const std::string bytes = golden_bytes("input_mp3_long_cbr.mp3");
    const std::string cut = bytes.substr(0, bytes.size() / 2);
    const FileContext::Length length = length_of_stream(cut);
    CHECK(length.kind == RKAU_LENGTH_ESTIMATE);
    CHECK(std::abs(length.seconds - (length_in_memory(bytes).seconds / 2.0)) < 0.1);
}

TEST_CASE("length: an MP3 stream gets an exact length from a count of its frames") {
    const std::string bytes = without_header(golden_bytes("input_mp3_long_vbr.mp3"));
    FileContext files(&smallest_blocks);
    files.add("music.mp3", bytes);
    const rkau_instance once = files.play(file_desc("music.mp3"));
    files.settle();
    CHECK(files.length(once).kind == RKAU_LENGTH_ESTIMATE);
    rkau_file_play_desc desc = file_desc("music.mp3");
    desc.loop = 1;
    desc.start_seconds = 0.5;
    const rkau_instance looped = files.play(desc);
    files.settle();
    files.settle();
    CHECK(files.length(looped) == length_in_memory(bytes));
}

TEST_CASE("length: an MP3 stream does not know it before its first blocks") {
    const std::string bytes = golden_bytes("input_mp3_long_vbr.mp3");
    FileContext files(&smallest_blocks);
    files.host.streams.set_mode(MemoryStreams::Mode::deferred);
    files.add("music.mp3", bytes);
    const rkau_instance instance = files.play(file_desc("music.mp3"));
    CHECK(files.length(instance).kind == RKAU_LENGTH_UNKNOWN);
    CHECK(rkau_context_update(files.get(), 0.0F) == RKAU_OK);
    CHECK(files.length(instance).kind == RKAU_LENGTH_UNKNOWN);
    files.settle();
    CHECK(files.length(instance) == length_in_memory(bytes));
}

TEST_CASE("file play: an MP3 stream with no audio ends with a warning that names the path") {
    FileContext files;
    files.add("music.mp3", id3v2_tag(5000));
    const rkau_instance instance = files.play(file_desc("music.mp3"));
    files.settle();
    CHECK(files.ended() == std::vector<rkau_instance>{instance});
    CHECK(files.host.diagnostics.text().starts_with("warning music.mp3:0:0 "));
}

TEST_CASE("file play: a start after the end of an MP3 file ends with no warning") {
    for (const std::string_view name : {"input_mp3_long_cbr.mp3", "input_mp3_long_vbr.mp3"}) {
        for (const std::string& bytes : {golden_bytes(name), without_header(golden_bytes(name))}) {
            for (const rkau_load_mode mode : load_modes) {
                FileContext files(&smallest_blocks);
                files.add("music.mp3", bytes);
                rkau_file_play_desc desc = file_desc("music.mp3", mode);
                desc.start_seconds = 100.0;
                const rkau_instance instance = files.play(desc);
                for (int round = 0; round < 8; ++round) {
                    files.settle();
                }
                CHECK(files.ended() == std::vector<rkau_instance>{instance});
                CHECK(files.host.diagnostics.text().empty());
            }
        }
    }
}
