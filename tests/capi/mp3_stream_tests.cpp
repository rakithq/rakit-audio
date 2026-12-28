// Tests of MP3 files with the load mode "stream" through the C API. A stream
// plays the samples of the same file in memory, which other tests compare with
// its WAV file.
#include "global_new_counter.hpp"
#include "golden_audio.hpp"
#include "loop_ending.hpp"
#include "mp3_support.hpp"
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_audio_debug.h"
#include "rakit_test.hpp"
#include "range_context.hpp"
#include "test_host.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::ape_tag;
using rakit::test::check_crossing;
using rakit::test::check_ending;
using rakit::test::check_loop;
using rakit::test::check_pitched_loop;
using rakit::test::check_starts;
using rakit::test::golden_bytes;
using rakit::test::id3v2_tag;
using rakit::test::load_key;
using rakit::test::max_difference;
using rakit::test::MemoryStreams;
using rakit::test::MusicContext;
using rakit::test::no_change;
using rakit::test::peak;
using rakit::test::played_part;
using rakit::test::PlayedLoop;
using rakit::test::range_tolerance;
using rakit::test::RangeContext;
using rakit::test::small_blocks;

namespace {

// A fixture, and the frames of its sound.
struct Mp3Input {
    std::string_view name;
    std::uint32_t sample_rate;
    std::size_t frames;
};
constexpr Mp3Input music_cbr{
    .name = "input_mp3_intro_loop_cbr.mp3",
    .sample_rate = 48000,
    .frames = 36000,
};
constexpr Mp3Input music_vbr{
    .name = "input_mp3_intro_loop_vbr.mp3",
    .sample_rate = 48000,
    .frames = 36000,
};
constexpr Mp3Input music_crc{
    .name = "input_mp3_intro_loop_crc.mp3",
    .sample_rate = 48000,
    .frames = 36000,
};
// These have many blocks of a stream, frames of two sizes for one bit rate, and
// frames that need bytes of the ones before them.
constexpr Mp3Input long_cbr{
    .name = "input_mp3_long_cbr.mp3",
    .sample_rate = 44100,
    .frames = 220500,
};
constexpr Mp3Input long_vbr{
    .name = "input_mp3_long_vbr.mp3",
    .sample_rate = 44100,
    .frames = 220500,
};
constexpr std::array<Mp3Input, 7> inputs{
    music_cbr,
    music_vbr,
    music_crc,
    long_cbr,
    long_vbr,
    Mp3Input{.name = "input_mp3_chord_stereo.mp3", .sample_rate = 44100, .frames = 11025},
    Mp3Input{.name = "input_mp3_tone_mono.mp3", .sample_rate = 22050, .frames = 6615},
};

// Small blocks, so that a short file has many of them, and the sample rate of
// `input`.
auto small_blocks_for(const Mp3Input& input) {
    return [&input](rkau_context_desc& desc) {
        small_blocks(desc);
        desc.sample_rate = input.sample_rate;
    };
}

// A context at the sample rate of `input` whose event "sound" plays `bytes` as
// a stream with small blocks. Each read takes an update.
class StreamContext : public RangeContext {
  public:
    StreamContext(const Mp3Input& input, const std::string& bytes, std::string_view settings)
        : RangeContext("sound.mp3", bytes, "load = 'stream'\n" + std::string(settings),
                       small_blocks_for(input), no_change) {
        host.streams.set_mode(MemoryStreams::Mode::deferred);
    }
    explicit StreamContext(const Mp3Input& input, std::string_view settings = "")
        : StreamContext(input, golden_bytes(input.name), settings) {}
};

// The keys of a loop between two frames, for StreamContext.
std::string loop_keys(const PlayedLoop& loop) {
    return "loop = true\nloop_start = " + std::to_string(loop.start) +
           "\nloop_end = " + std::to_string(loop.end);
}

// The size of the first frame of `bytes`, which is the header of the encoder.
std::size_t header_frame_size(const std::string& bytes) {
    return bytes.find(bytes.substr(0, 2), 2);
}

// `bytes` without the last 10 frames or more, so that its header is wrong.
std::string without_end(const std::string& bytes) {
    return bytes.substr(0, bytes.size() - 5000);
}

// The sound of `bytes` after silent frames of 320 kbit/s, with no header of an
// encoder.
constexpr std::size_t large_frame_size = 1044;
std::string with_large_frames(const std::string& bytes, int count) {
    std::string silent("\xFF\xFB\xE0\xC0", 4);
    silent.resize(large_frame_size, '\0');
    std::string result;
    for (int frame = 0; frame < count; ++frame) {
        result += silent;
    }
    return result + bytes.substr(header_frame_size(bytes));
}

// The bytes of the reads from the read `first_read` on.
std::size_t bytes_read(const RangeContext& range, std::size_t first_read) {
    std::size_t bytes = 0;
    const std::vector<MemoryStreams::ByteRange> reads = range.host.streams.read_ranges();
    for (std::size_t index = first_read; index < reads.size(); ++index) {
        bytes += reads[index].size;
    }
    return bytes;
}

// All frames of `bytes`, from the file in memory.
std::vector<float> all_frames(const Mp3Input& input, const std::string& bytes) {
    const RangeContext range("sound.mp3", bytes, "load = 'decoded'", small_blocks_for(input),
                             no_change);
    CHECK(range.ok());
    const rkau_instance instance = range.play_at(0.0);
    // One call: the position at the end, before the next update, is the length.
    const std::size_t most = input.frames + 48000;
    std::vector<float> samples(most * 2);
    rkau_context_render(range.context, samples.data(), static_cast<std::uint32_t>(most));
    const double seconds = range.position(instance);
    samples.resize(static_cast<std::size_t>(std::lround(seconds * input.sample_rate)) * 2);
    return samples;
}

// Plays a loop of `bytes` over one jump and compares it with `whole`, the sound
// of the file. An end of 0 is the end of the file.
void check_loop_of(const Mp3Input& input, const std::string& bytes, const std::vector<float>& whole,
                   PlayedLoop loop) {
    const StreamContext range(input, bytes,
                              "loop = true\nloop_start = " + std::to_string(loop.start) +
                                  (loop.end > 0 ? "\nloop_end = " + std::to_string(loop.end) : ""));
    REQUIRE(range.ok());
    loop.end = loop.end > 0 ? loop.end : whole.size() / 2;
    const std::size_t frames = loop.end + 20000;
    range.play_at(0.0);
    CHECK(max_difference(range.render(frames), played_part(whole, 0, frames, loop)) <
          range_tolerance);
    CHECK(range.host.streams.errors() == 0);
}

// The sum of what two plays give at the same time.
std::vector<float> sum_of(std::vector<float> first, const std::vector<float>& second) {
    for (std::size_t index = 0; index < first.size(); ++index) {
        first[index] += second[index];
    }
    return first;
}

rkau_instance play_now(const RangeContext& range) {
    rkau_instance instance = 0;
    CHECK(rkau_event_play(range.context, range.event(), &instance) == RKAU_OK);
    return instance;
}

void update_times(const RangeContext& range, int updates) {
    for (int count = 0; count < updates; ++count) {
        range.update();
    }
}

// Ends `instance` and lets its stream close.
void stop(const RangeContext& range, rkau_instance instance) {
    CHECK(rkau_instance_stop(range.context, instance, 0.0F) == RKAU_OK);
    range.settle();
    static_cast<void>(range.render(256));
}

// The frame of `file` at which `played` starts, near the frame `near`, or the
// size of the file when it is not the same sound. The start of the play fades in.
std::size_t find_place(const std::vector<float>& file, const std::vector<float>& played,
                       std::size_t near, std::size_t most) {
    constexpr std::size_t fade = 512;
    constexpr std::size_t count = 2048;
    for (std::size_t place = near - std::min(near, most); place <= near + most; ++place) {
        if ((place + fade + count) * 2 > file.size()) {
            break;
        }
        bool same = true;
        for (std::size_t index = fade * 2; same && index < (fade + count) * 2; ++index) {
            same = std::abs(file[(place * 2) + index] - played[index]) < range_tolerance;
        }
        if (same) {
            return place;
        }
    }
    return file.size();
}

} // namespace

TEST_CASE("an MP3 stream plays the samples of the file in memory, from its start to its end") {
    for (const Mp3Input& input : inputs) {
        const StreamContext range(input);
        REQUIRE(range.ok());
        const std::vector<float> whole = range.whole(input.frames);
        CHECK(peak(whole) > 0.1F);
        const rkau_instance instance = range.play_at(0.0);
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
        // Silence follows the last frame.
        const std::size_t frames = input.frames + 512;
        CHECK(max_difference(range.render(frames), played_part(whole, 0, frames)) <
              range_tolerance);
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(range.host.diagnostics.text().empty());
        CHECK(range.host.streams.errors() == 0);
    }
}

TEST_CASE("start position: an MP3 stream with one bit rate starts at the exact frame") {
    // Most frames of this file need bytes of the frames before them, and some
    // have a padding byte.
    const std::string whole = golden_bytes(long_cbr.name);
    std::vector<std::size_t> starts{1, 2, 1105, 1151, 1152, 1153, 219999, 220499};
    for (std::size_t start = 3001; start < long_cbr.frames; start += 13007) {
        starts.push_back(start);
    }
    const StreamContext range(long_cbr);
    check_starts(range, starts, long_cbr.frames);
    CHECK(range.state(range.play_at(5.0)) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(range.host.streams.errors() == 0);
    // With no header of the encoder, only the sizes of the frames tell it.
    const std::string plain = whole.substr(header_frame_size(whole));
    constexpr std::size_t plain_frames = std::size_t{193} * 1152;
    check_starts(StreamContext(long_cbr, plain, ""), starts, plain_frames);
}

TEST_CASE("loop points: a stream of each MP3 file loops at the exact frames") {
    for (const Mp3Input& input : inputs) {
        for (const PlayedLoop& loop : {
                 PlayedLoop{.start = 0, .end = input.frames},
                 PlayedLoop{.start = 0, .end = (input.frames * 3 / 4) + 1},
                 PlayedLoop{.start = input.frames / 3, .end = input.frames},
                 PlayedLoop{.start = 100, .end = input.frames - 700},
             }) {
            // A stream has a shortest loop. For the long files, two loops are
            // enough.
            if (loop.end - loop.start < input.sample_rate / 4 ||
                (input.frames == long_cbr.frames && loop.start == 0)) {
                continue;
            }
            const StreamContext range(input, loop_keys(loop));
            check_loop(range, loop, input.frames);
            CHECK(range.host.diagnostics.text().empty());
            CHECK(range.host.streams.errors() == 0);
        }
    }
}

TEST_CASE("start position: a cut MP3 stream with one bit rate starts at the exact frame") {
    // A last frame that is not whole, and bytes after the last frame. The size of
    // the file does not tell the count of its frames then.
    const std::string bytes = golden_bytes(long_cbr.name);
    const std::string headless = bytes.substr(header_frame_size(bytes));
    for (const std::string& changed : {
             without_end(bytes),
             without_end(headless),
             bytes + std::string(100, '\0'),
             headless + std::string(100, '\0'),
         }) {
        const std::vector<float> whole = all_frames(long_cbr, changed);
        for (const std::size_t start : {20000U, 90001U, 150000U}) {
            const StreamContext range(long_cbr, changed, "");
            REQUIRE(range.ok());
            range.play_at(range.seconds(start));
            // After it, the silence of the encoder plays.
            const std::size_t frames = (whole.size() / 2) - start;
            CHECK(max_difference(range.render(frames),
                                 played_part(whole, start, frames, {}, range.fade_frames())) <
                  range_tolerance);
        }
    }
}

TEST_CASE("a looped MP3 stream counts no frames when its header tells one bit rate") {
    const std::string bytes = golden_bytes(long_cbr.name);
    const auto loop_reads = [](const std::string& changed) {
        const StreamContext looped(long_cbr, changed, loop_keys({.start = 60000, .end = 150000}));
        looped.host.streams.record_reads();
        looped.play_at(0.0);
        return bytes_read(looped, 0);
    };
    // Without the header, the next frames can have another bit rate.
    CHECK(loop_reads(bytes) + 10000 < loop_reads(bytes.substr(header_frame_size(bytes))));
}

namespace {

// Plays long_vbr, whose bytes are `bytes`, from places in the middle. `file` has
// all frames of the file, with the silence of its encoder. The places can be
// wrong by `most` frames.
void check_near_starts(const std::string& bytes, const std::vector<float>& file, std::size_t most) {
    const StreamContext range(long_vbr, bytes, "");
    REQUIRE(range.ok());
    const std::size_t file_frames = file.size() / 2;
    for (const std::size_t start : {50000U, 90001U, 140000U}) {
        const rkau_instance instance = range.play_at(range.seconds(start));
        double position = 0.0;
        CHECK(rkau_instance_get_play_position(range.context, instance, &position) == RKAU_OK);
        CHECK(std::abs(position - range.seconds(start)) < 1e-4);
        const std::vector<float> played = range.render(file_frames);
        // It is the sound from there on, with no wrong sample at the jump.
        const std::size_t place = find_place(file, played, start, most);
        REQUIRE(place < file_frames);
        // It plays to the real end of the file, and then ends.
        CHECK(max_difference(played, played_part(file, place, file_frames, {},
                                                 range.fade_frames())) < range_tolerance);
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    }
    const rkau_instance late = range.play_at(1000.0);
    CHECK(peak(range.render(8192)) == 0.0F);
    CHECK(range.state(late) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(range.host.streams.errors() == 0);
}

} // namespace

TEST_CASE("start position: an MP3 stream with a variable bit rate starts near the frame") {
    const std::string bytes = golden_bytes(long_vbr.name);
    const std::string plain = bytes.substr(header_frame_size(bytes));
    const RangeContext decoded("sound.mp3", plain, "load = 'decoded'", small_blocks_for(long_vbr),
                               no_change);
    const std::vector<float> file = decoded.whole(std::size_t{194} * 1152);
    // The header has a table of places. Without it, the mean of the first frames
    // tells the place.
    check_near_starts(bytes, file, 4000);
    check_near_starts(plain, file, 40000);
}

TEST_CASE("start position: an MP3 stream of joined files starts near the frame in each part") {
    // The header of the encoder tells only the first part.
    for (const Mp3Input& input : {long_cbr, long_vbr}) {
        const std::string part = golden_bytes(input.name);
        std::string bytes = part;
        bytes.append(part).append(part);
        Mp3Input joined = input;
        joined.frames *= 3;
        const std::vector<float> file = all_frames(joined, bytes);
        for (const std::size_t start : {100000U, 300000U, 550000U}) {
            const StreamContext range(joined, bytes, "");
            REQUIRE(range.ok());
            range.play_at(range.seconds(start));
            CHECK(find_place(file, range.render(8192), start, 10000) < file.size());
        }
    }
}

TEST_CASE("start position: the table of the encoder tells the place in an MP3 stream") {
    // The first third of the frames has most of the bytes. The table has 256 parts
    // of the file for each hundredth part of its time.
    const std::string music = golden_bytes(long_vbr.name);
    const std::string audio = with_large_frames(music, 100);
    std::string header = music.substr(0, header_frame_size(music));
    const std::size_t size = header.size() + audio.size();
    const std::size_t numbers = header.find("Xing") + 8;
    constexpr std::size_t frames = 292;
    std::size_t place = numbers;
    for (const std::size_t number : {frames, size}) {
        for (const unsigned shift : {24U, 16U, 8U, 0U}) {
            header[place++] = static_cast<char>((number >> shift) & 0xFFU);
        }
    }
    for (std::size_t part = 0; part < 100; ++part) {
        const std::size_t frame = part * frames / 100;
        const std::size_t byte =
            frame < 100 ? frame * large_frame_size
                        : (100 * large_frame_size) +
                              ((frame - 100) * (audio.size() - (100 * large_frame_size)) / 192);
        header[numbers + 8 + part] = static_cast<char>(byte * 256 / size);
    }
    Mp3Input input = long_vbr;
    input.frames += std::size_t{100} * 1152;
    const std::vector<float> file = all_frames(input, audio);
    for (const std::size_t start : {180000U, 250001U, 300000U}) {
        const StreamContext range(input, header + audio, "");
        REQUIRE(range.ok());
        range.play_at(range.seconds(start));
        // With no table, the error is 100000 frames and more.
        CHECK(find_place(file, range.render(8192), start, 25000) < file.size());
    }
}

TEST_CASE("start position: an MP3 stream has all bytes for its first frame after a near jump") {
    // The frames of these files need many bytes of the ones before them. One large
    // frame makes the bit rate of the first file variable.
    const std::string cbr = with_large_frames(golden_bytes(long_cbr.name), 1);
    for (const std::string& bytes : {cbr, golden_bytes(long_vbr.name)}) {
        const std::vector<float> file = all_frames(long_vbr, bytes);
        for (std::size_t start = 30000; start < 130000; start += 5001) {
            const StreamContext range(long_vbr, bytes, "");
            REQUIRE(range.ok());
            range.play_at(range.seconds(start));
            const std::vector<float> played = range.render(8192);
            const std::size_t place = find_place(file, played, start, 60000);
            REQUIRE(place < file.size() / 2);
            CHECK(max_difference(played, played_part(file, place, 8192, {}, range.fade_frames())) <
                  range_tolerance);
        }
    }
}

TEST_CASE("start position: an MP3 stream with large frames at its start plays from each place") {
    // The mean of the first frames tells a place after the end of the file.
    const std::string bytes = with_large_frames(golden_bytes(long_vbr.name), 100);
    Mp3Input input = long_vbr;
    input.frames += std::size_t{100} * 1152;
    const std::vector<float> whole = all_frames(input, bytes);
    CHECK(whole.size() / 2 > input.frames);
    for (const std::size_t start : {200000U, 300001U}) {
        const StreamContext range(input, bytes, "");
        REQUIRE(range.ok());
        range.play_at(range.seconds(start));
        CHECK(max_difference(range.render(30000),
                             played_part(whole, start, 30000, {}, range.fade_frames())) <
              range_tolerance);
    }
}

TEST_CASE("an MP3 stream plays to its end when its size only looks like one bit rate") {
    // The size is the one of some large frames, as at the start.
    std::string bytes = with_large_frames(golden_bytes(long_vbr.name), 100);
    constexpr double mean_size = 1152.0 * 320000 / 8 / 44100;
    bytes.resize(static_cast<std::size_t>(std::lround(
                     std::ceil(static_cast<double>(bytes.size()) / mean_size) * mean_size)),
                 '\0');
    Mp3Input input = long_vbr;
    input.frames += std::size_t{100} * 1152;
    const std::vector<float> whole = all_frames(input, bytes);
    const StreamContext range(input, bytes, "");
    REQUIRE(range.ok());
    range.play_at(0.0);
    CHECK(max_difference(range.render(whole.size() / 2), whole) < range_tolerance);
    // The loop is after the end that the size tells.
    check_loop_of(input, bytes, whole, {.start = 200000, .end = 280000});
    check_loop_of(input, bytes, whole, {.start = 200000, .end = 0});
    // The loop is before it, where the frames have other bit rates.
    check_loop_of(input, bytes, whole, {.start = 120000, .end = 135000});
}

TEST_CASE("an MP3 stream loops right when a part in its middle has another bit rate") {
    // 20 silent frames of 128 kbit/s have the bytes of 40 frames of this file. So
    // each byte that the bit rate of the first frames tells has a frame.
    const std::string music = golden_bytes(long_cbr.name);
    std::string silent("\xFF\xFB\x92\xC0", 4);
    silent.resize(418, '\0');
    std::string part;
    for (int frame = 0; frame < 20; ++frame) {
        part += silent;
    }
    const std::string sync = music.substr(0, 2);
    std::string joined = music;
    joined.insert(music.rfind(sync, 15000), part);
    Mp3Input input = long_cbr;
    input.frames += std::size_t{20} * 1152;
    for (const std::string& bytes : {joined, joined.substr(header_frame_size(joined))}) {
        const std::vector<float> whole = all_frames(input, bytes);
        check_loop_of(input, bytes, whole, {.start = 30000, .end = 180000});
        check_loop_of(input, bytes, whole, {.start = 150000, .end = 200000});
        check_loop_of(input, bytes, whole, {.start = 150000, .end = 0});
    }
}

TEST_CASE("an MP3 stream loops right when another frame starts at the calculated byte") {
    // The first frames have one bit rate. The place of the loop start, calculated
    // from it, is the one of another frame: bytes that are no frame move it there.
    constexpr double mean_size = 1152.0 * 320000 / 8 / 44100;
    constexpr std::size_t large_end = 100 * large_frame_size;
    const std::string bytes = with_large_frames(golden_bytes(long_vbr.name), 100);
    const std::string sync = bytes.substr(large_end, 2);
    const auto calculated = static_cast<std::size_t>(102 * mean_size);
    Mp3Input input = long_vbr;
    input.frames += std::size_t{100} * 1152;
    for (std::size_t frame = bytes.rfind(sync, calculated); frame > large_end;
         frame = bytes.rfind(sync, frame - 1)) {
        std::string moved = bytes;
        moved.insert(large_end, calculated - frame, '\0');
        check_loop_of(input, moved, all_frames(input, moved), {.start = 120000, .end = 135000});
    }
}

TEST_CASE("an MP3 stream leaves out the silence at its end with each byte count of an encoder") {
    // The count has the header frame of the encoder or not.
    std::string bytes = golden_bytes(long_vbr.name);
    const std::vector<float> whole = all_frames(long_vbr, bytes);
    const std::size_t count = bytes.find("Xing") + 12;
    const std::size_t size = bytes.size() - header_frame_size(bytes);
    bytes[count + 2] = static_cast<char>(size >> 8U);
    bytes[count + 3] = static_cast<char>(size & 0xFFU);
    const StreamContext range(long_vbr, bytes, "");
    REQUIRE(range.ok());
    range.play_at(0.0);
    CHECK(max_difference(range.render(long_vbr.frames), whole) < range_tolerance);
    CHECK(peak(range.render(4096)) == 0.0F);
}

TEST_CASE("start position: an MP3 stream with a variable bit rate is exact near its start") {
    const StreamContext range(long_vbr);
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(long_vbr.frames);
    const rkau_instance instance = range.play_at(range.seconds(1500));
    CHECK(max_difference(range.render(4096), played_part(whole, 1500, 4096, {},
                                                         range.fade_frames())) < range_tolerance);
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("an MP3 stream with a large cover picture reads no part of the picture after its start") {
    // More than 1 MB, and as many blocks of a stream.
    constexpr std::size_t picture = 1500000;
    const std::string music = golden_bytes(music_cbr.name);
    const std::string bytes = id3v2_tag(picture) + music;
    const RangeContext range("sound.mp3", bytes, "load = 'stream'");
    REQUIRE(range.ok());
    const std::vector<float> whole = range.whole(music_cbr.frames);
    range.host.streams.record_reads();
    range.play_at(0.0);
    CHECK(max_difference(range.render(music_cbr.frames), whole) < range_tolerance);
    // The first blocks come before the size of the tag is known.
    constexpr std::uint64_t ring = std::uint64_t{5} * 32768;
    const std::uint64_t audio = bytes.size() - music.size();
    const std::vector<MemoryStreams::ByteRange> reads = range.host.streams.read_ranges();
    CHECK(!reads.empty());
    for (const MemoryStreams::ByteRange& read : reads) {
        CHECK(read.offset + read.size <= ring || read.offset >= audio);
    }
}

TEST_CASE("an MP3 stream finds its first frame after other bytes, at each place in its blocks") {
    // A tag that tells a wrong size, inside the file or not, and then other bytes.
    // The stream has 3 blocks of 4096 bytes.
    const std::string music = golden_bytes(long_vbr.name);
    const std::vector<float> whole = all_frames(long_vbr, music);
    const std::string endless = id3v2_tag(0).substr(0, 6) + std::string(4, '\x7F');
    for (const std::string& tag : {endless, id3v2_tag(0, 20000)}) {
        for (const std::size_t size :
             {0U, 30U, 3000U, 5000U, 8000U, 12000U, 12270U, 12288U, 30000U}) {
            std::string bytes = tag;
            bytes.append(size, '\x55').append(music);
            const StreamContext range(long_vbr, bytes, "");
            REQUIRE(range.ok());
            range.play_at(0.0);
            CHECK(max_difference(range.render(long_vbr.frames), whole) < range_tolerance);
            CHECK(range.host.streams.errors() == 0);
        }
    }
}

TEST_CASE("a looped MP3 stream with a variable bit rate counts its frames only once") {
    constexpr PlayedLoop loop{.start = 100000, .end = 200000};
    const StreamContext range(long_vbr, loop_keys(loop));
    REQUIRE(range.ok());
    range.host.streams.record_reads();
    stop(range, range.play_at(0.0));
    const std::size_t first_reads = range.host.streams.read_ranges().size();
    const std::size_t first = bytes_read(range, 0);
    stop(range, range.play_at(0.0));
    const std::size_t second = bytes_read(range, first_reads);
    // The count reads the file up to the loop end, and some of the ending.
    CHECK(first > second + 30000);
    // A start position uses the kept places too.
    const std::vector<float> whole = range.whole(long_vbr.frames);
    const rkau_instance instance = range.play_at(range.seconds(150000));
    CHECK(max_difference(range.render(20000), played_part(whole, 150000, 20000, loop,
                                                          range.fade_frames())) < range_tolerance);
    CHECK(range.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
}

TEST_CASE("an MP3 stream leaves its loop with no gap, at its end and at once") {
    for (const Mp3Input& input : {music_cbr, music_vbr, long_cbr, long_vbr}) {
        const PlayedLoop loop{.start = input.frames / 5, .end = input.frames * 3 / 5};
        check_ending(StreamContext(input, loop_keys(loop)), loop, input.frames);
        check_crossing(
            StreamContext(input, loop_keys(loop) + "\nloop_exit = 'now'\nloop_exit_fade = 0.01"),
            loop, input.frames, input.sample_rate / 100);
    }
}

TEST_CASE("a looped MP3 stream plays at another pitch as the decoded file") {
    for (const Mp3Input& input : {music_cbr, music_vbr}) {
        check_pitched_loop("sound.mp3", golden_bytes(input.name), no_change);
    }
}

namespace {

// A loop whose first play counts most of the frames of the file, which takes 5
// updates and more with small blocks.
constexpr PlayedLoop counted_loop{.start = 60000, .end = 170000};
constexpr int most_count_updates = 14;

// The frames that a play of `whole` with this loop gives over one jump.
constexpr std::size_t counted_frames = 190000;
std::vector<float> counted_play(const std::vector<float>& whole,
                                const PlayedLoop& loop = counted_loop) {
    return played_part(whole, 0, counted_frames, loop);
}

} // namespace

TEST_CASE("a loop start near the end of an MP3 stream loops the whole sound") {
    // The rest of the sound is shorter than the shortest loop.
    for (const Mp3Input& input : {long_cbr, long_vbr}) {
        const std::string bytes = golden_bytes(input.name);
        for (const std::string& file : {
                 bytes,
                 bytes.substr(header_frame_size(bytes)),
                 bytes.substr(header_frame_size(bytes)) + "junk",
             }) {
            const std::vector<float> whole = all_frames(input, file);
            const std::size_t length = whole.size() / 2;
            for (const std::size_t rest : {1000U, 8000U}) {
                const StreamContext range(
                    input, file, "loop = true\nloop_start = " + std::to_string(length - rest));
                REQUIRE(range.ok());
                range.play_at(0.0);
                CHECK(max_difference(range.render(length + 20000),
                                     played_part(whole, 0, length + 20000,
                                                 {.start = 0, .end = length})) < range_tolerance);
            }
        }
    }
}

TEST_CASE("a looped MP3 stream with no header tells its position after the jump") {
    for (const Mp3Input& input : {long_cbr, long_vbr}) {
        const std::string bytes = golden_bytes(input.name);
        const std::string headless = bytes.substr(header_frame_size(bytes));
        const std::size_t length = all_frames(input, headless).size() / 2;
        const StreamContext range(input, headless, "loop = true\nloop_start = 100000");
        REQUIRE(range.ok());
        const rkau_instance instance = range.play_at(0.0);
        static_cast<void>(range.render(length + 10000));
        CHECK(std::abs(range.position(instance) - range.seconds(110000)) < 1e-4);
    }
}

TEST_CASE("two plays of a looped MP3 stream share one count of its frames") {
    for (int updates = 0; updates < most_count_updates; ++updates) {
        const StreamContext range(long_vbr, loop_keys(counted_loop));
        REQUIRE(range.ok());
        const std::vector<float> expected = counted_play(range.whole(long_vbr.frames));
        range.host.streams.record_reads();
        play_now(range);
        update_times(range, updates);
        // The first play still counts, or it is ready.
        play_now(range);
        range.settle();
        const std::size_t both = bytes_read(range, 0);
        CHECK(max_difference(range.render(counted_frames), sum_of(expected, expected)) <
              range_tolerance);
        // One count needs less than the file, and the rest of a start is small.
        CHECK(both < (2 * golden_bytes(long_vbr.name).size()) + 60000);
        CHECK(range.host.streams.errors() == 0);
    }
}

TEST_CASE("an MP3 stream that stops while it counts leaves the count to the next play") {
    std::size_t last_bytes = 0;
    for (int updates = 0; updates < most_count_updates; ++updates) {
        const StreamContext range(long_vbr, loop_keys(counted_loop));
        REQUIRE(range.ok());
        const std::vector<float> expected = counted_play(range.whole(long_vbr.frames));
        const rkau_instance first = play_now(range);
        update_times(range, updates);
        CHECK(rkau_instance_stop(range.context, first, 0.0F) == RKAU_OK);
        range.settle();
        static_cast<void>(range.render(256));
        CHECK(range.host.streams.open_streams() == 0);
        range.host.streams.record_reads();
        range.play_at(0.0);
        last_bytes = bytes_read(range, 0);
        CHECK(max_difference(range.render(counted_frames), expected) < range_tolerance);
        CHECK(range.host.streams.errors() == 0);
    }
    // The next play goes on where the last one stopped.
    const StreamContext fresh(long_vbr, loop_keys(counted_loop));
    fresh.host.streams.record_reads();
    fresh.play_at(0.0);
    CHECK(last_bytes + 20000 < bytes_read(fresh, 0));
}

namespace {

// The file changes to `next` while a play counts the old one, and a second play
// starts. `told` is true when the game tells the change.
void check_changed_file(const std::string& next, bool told) {
    const std::vector<float> new_sound = StreamContext(long_vbr, next, "").whole(long_vbr.frames);
    for (int updates = 0; updates < most_count_updates; updates += 2) {
        const StreamContext range(long_vbr, loop_keys(counted_loop));
        REQUIRE(range.ok());
        const std::vector<float> old_sound = range.whole(long_vbr.frames);
        play_now(range);
        update_times(range, updates);
        range.host.streams.add("sound.mp3", next);
        if (told) {
            range.host.files.add("sound.mp3", next);
            CHECK(rkau_file_changed(range.context, "sound.mp3", 9) == RKAU_OK);
        }
        play_now(range);
        range.settle();
        // A play opens its file at the first update.
        const std::vector<float>& first_sound = updates == 0 ? new_sound : old_sound;
        CHECK(max_difference(range.render(counted_frames),
                             sum_of(counted_play(first_sound), counted_play(new_sound))) <
              range_tolerance);
        CHECK(range.host.streams.errors() == 0);
    }
}

} // namespace

TEST_CASE("an MP3 file that changes while a play counts it plays its new version") {
    for (const std::string& next :
         {golden_bytes(long_cbr.name), without_end(golden_bytes(long_vbr.name))}) {
        check_changed_file(next, true);
        check_changed_file(next, false);
    }
}

TEST_CASE("a new MP3 file with the size of the old one gets new places") {
    const std::string bytes = golden_bytes(long_vbr.name);
    const std::size_t header = header_frame_size(bytes);
    // The first frame starts at the same byte, or after a tag. With large frames at
    // the start, the same bytes have earlier frames.
    std::string same_start = bytes.substr(0, header) + with_large_frames(bytes, 10);
    same_start.resize(bytes.size());
    const std::string tag = id3v2_tag(1000);
    const std::string other_start = tag + bytes.substr(0, bytes.size() - tag.size());
    for (const std::string& next : {same_start, other_start}) {
        CHECK(next.size() == bytes.size());
        const std::vector<float> whole = all_frames(long_vbr, next);
        const StreamContext range(long_vbr, "loop = true\nloop_start = 100000");
        REQUIRE(range.ok());
        stop(range, range.play_at(0.0));
        range.host.streams.add("sound.mp3", next);
        if (next == same_start) {
            // Only the game can tell this change.
            range.host.files.add("sound.mp3", next);
            CHECK(rkau_file_changed(range.context, "sound.mp3", 9) == RKAU_OK);
        }
        range.play_at(0.0);
        const std::size_t frames = (whole.size() / 2) + 20000;
        CHECK(max_difference(
                  range.render(frames),
                  played_part(whole, 0, frames, {.start = 100000, .end = whole.size() / 2})) <
              range_tolerance);
    }
}

TEST_CASE("an event file that changes the loop end while a play counts gives the new loop") {
    constexpr PlayedLoop longer{.start = 60000, .end = 210000};
    for (int updates = 0; updates < most_count_updates; ++updates) {
        const StreamContext range(long_vbr, loop_keys(counted_loop));
        REQUIRE(range.ok());
        const std::vector<float> whole = range.whole(long_vbr.frames);
        play_now(range);
        update_times(range, updates);
        range.host.files.add("events.toml", "[events.sound]\nsounds = ['sound.mp3']\n"
                                            "load = 'stream'\n" +
                                                loop_keys(longer));
        CHECK(rkau_file_changed(range.context, "events.toml", 11) == RKAU_OK);
        play_now(range);
        range.settle();
        CHECK(max_difference(range.render(counted_frames),
                             sum_of(counted_play(whole), counted_play(whole, longer))) <
              range_tolerance);
        CHECK(range.host.streams.errors() == 0);
    }
}

TEST_CASE("an MP3 stream whose host fails while it counts ends, and the next play works") {
    using Fault = void (*)(MemoryStreams&, bool);
    constexpr std::array<Fault, 3> faults{
        [](MemoryStreams& streams, bool fails) { streams.fail_reads(fails); },
        [](MemoryStreams& streams, bool fails) { streams.short_reads(fails); },
        [](MemoryStreams& streams, bool fails) { streams.refuse_reads(fails); },
    };
    for (const Fault fault : faults) {
        for (int updates = 0; updates < most_count_updates; updates += 3) {
            const StreamContext range(long_vbr, loop_keys(counted_loop));
            REQUIRE(range.ok());
            const std::vector<float> expected = counted_play(range.whole(long_vbr.frames));
            const rkau_instance first = play_now(range);
            update_times(range, updates);
            fault(range.host.streams, true);
            range.settle();
            CHECK(peak(range.render(4096)) < 1.0F);
            fault(range.host.streams, false);
            range.settle();
            // It ended, or it waited for the host.
            static_cast<void>(rkau_instance_stop(range.context, first, 0.0F));
            range.settle();
            static_cast<void>(range.render(256));
            CHECK(range.state(first) == RKAU_INSTANCE_STATE_ENDED);
            CHECK(range.host.streams.open_streams() == 0);
            range.play_at(0.0);
            CHECK(max_difference(range.render(counted_frames), expected) < range_tolerance);
        }
    }
}

TEST_CASE("a damaged MP3 stream with one bit rate ends when the host fails or its start is late") {
    std::string damaged = golden_bytes(long_cbr.name);
    damaged.replace(20000, 300, 300, '\0');
    for (int updates = 0; updates < 30; updates += 2) {
        const StreamContext range(long_cbr, damaged, loop_keys({.start = 108000, .end = 170000}));
        REQUIRE(range.ok());
        const rkau_instance instance = play_now(range);
        update_times(range, updates);
        range.host.streams.fail_reads(true);
        update_times(range, 100);
        static_cast<void>(range.render(long_cbr.frames));
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(range.host.streams.open_streams() == 0);
    }
    // The damage is at the end, and the start comes after the last good frame.
    std::string cut = golden_bytes(long_cbr.name);
    cut.replace(cut.size() - 1700, 1700, 1700, '\0');
    const StreamContext range(long_cbr, cut, "");
    const rkau_instance late = range.play_at(range.seconds(218000));
    update_times(range, 100);
    CHECK(peak(range.render(8192)) == 0.0F);
    CHECK(range.state(late) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(range.host.streams.open_streams() == 0);
}

TEST_CASE("an MP3 stream whose host reads inside its calls plays the same") {
    for (const Mp3Input& input : {long_cbr, long_vbr}) {
        StreamContext range(input, loop_keys(counted_loop));
        range.host.streams.set_mode(MemoryStreams::Mode::synchronous);
        check_loop(range, counted_loop, input.frames);
    }
}

TEST_CASE("a damaged MP3 stream with one bit rate loops as the file in memory") {
    // Zeros in place of a frame: the places that the bit rate tells are wrong.
    const std::string bytes = golden_bytes(long_cbr.name);
    std::string damaged = bytes;
    const std::size_t place = 20000;
    damaged.replace(place, 300, 300, '\0');
    const std::vector<float> whole = StreamContext(long_cbr, damaged, "").whole(long_cbr.frames);
    // The frames of the file that play before the damage and after it.
    const std::size_t near = place / 209 * 1152;
    for (const PlayedLoop& loop : {
             PlayedLoop{.start = near - 1200, .end = near + 60000},
             PlayedLoop{.start = 20000, .end = near + 1000},
         }) {
        const StreamContext range(long_cbr, damaged, loop_keys(loop));
        REQUIRE(range.ok());
        range.play_at(0.0);
        CHECK(max_difference(range.render(250000), played_part(whole, 0, 250000, loop)) <
              range_tolerance);
        CHECK(range.host.streams.errors() == 0);
    }
    // A start position there is near the frame.
    const StreamContext once(long_cbr, damaged, "");
    CHECK(once.state(once.play_at(once.seconds(near))) == RKAU_INSTANCE_STATE_PLAYING);
    CHECK(peak(once.render(8192)) > 0.1F);
}

TEST_CASE("a damaged MP3 stream loops at the exact frames, wherever the loop starts") {
    constexpr std::size_t place = 20000;
    for (const Mp3Input& input : {long_cbr, long_vbr}) {
        const std::string bytes = golden_bytes(input.name);
        // The bytes of some frames, the start of one, and bytes that are not there:
        // the frames after them come earlier than the bit rate tells.
        std::string zeros = bytes;
        zeros.replace(place, 300, 300, '\0');
        std::string broken = bytes;
        broken.replace(bytes.find(bytes.substr(0, 2), place) + 4, 17, 17, '\xFF');
        std::string moved = bytes;
        moved.erase(place, 100);
        moved.append(100, '\0');
        for (const std::string& damaged : {zeros, broken, moved}) {
            const std::vector<float> whole = all_frames(input, damaged);
            // The first start is before the damage, and the last one after it. With
            // one bit rate, damage far before a place is not seen there.
            const bool calculated = input.name == long_cbr.name;
            const std::size_t first = calculated ? 105000 : 60000;
            for (std::size_t start = first; start < first + (calculated ? 8000 : 14000);
                 start += 1152) {
                check_loop_of(input, damaged, whole, {.start = start, .end = start + 30000});
            }
        }
    }
}

TEST_CASE("a loop of a damaged MP3 stream plays right after another loop counted the file") {
    // The first loop finds the damage and counts. The second one is after it, where
    // the bit rate tells other places than the count.
    std::string damaged = golden_bytes(long_cbr.name);
    damaged.replace(12540, 8360, 8360, '\0');
    const std::vector<float> whole = all_frames(long_cbr, damaged);
    constexpr PlayedLoop first{.start = 74880, .end = 138240};
    constexpr PlayedLoop second{.start = 138240, .end = 161280};
    const StreamContext range(long_cbr, damaged,
                              loop_keys(first) +
                                  "\n[events.second]\nsounds = ['sound.mp3']\nload = 'stream'\n" +
                                  loop_keys(second));
    REQUIRE(range.ok());
    stop(range, range.play_at(0.0));
    rkau_instance instance = 0;
    CHECK(rkau_event_play(range.context, range.event("second"), &instance) == RKAU_OK);
    range.settle();
    CHECK(max_difference(range.render(250000), played_part(whole, 0, 250000, second)) <
          range_tolerance);
}

TEST_CASE("a looped MP3 stream with a tag at its end has no gap at its jump") {
    for (const Mp3Input& input : {long_cbr, long_vbr}) {
        const std::string bytes = golden_bytes(input.name);
        const std::vector<float> whole = all_frames(input, bytes);
        for (const std::size_t size : {100U, 5000U, 20000U, 200000U}) {
            check_loop_of(input, bytes + ape_tag(size), whole, {.start = 0, .end = 0});
        }
    }
    // The first blocks have all of the audio, and a part of the tag.
    const std::string bytes = golden_bytes("input_mp3_chord_stereo.mp3");
    const Mp3Input chord{
        .name = "input_mp3_chord_stereo.mp3",
        .sample_rate = 44100,
        .frames = 11025,
    };
    constexpr PlayedLoop whole_loop{};
    check_loop_of(chord, bytes + ape_tag(200000), all_frames(chord, bytes), whole_loop);
}

TEST_CASE("a long damaged part of an MP3 stream takes some render calls, and is no underrun") {
    // All bytes are read in time, so only the limit for the audio thread holds
    // the sound back.
    constexpr std::size_t place = 20000;
    constexpr std::size_t damage = 100000;
    std::string bytes = golden_bytes(long_cbr.name);
    const std::size_t cut = bytes.find(bytes.substr(0, 2), place);
    bytes.insert(cut, damage, '\x55');
    const RangeContext range(
        "sound.mp3", bytes, "load = 'stream'",
        [](rkau_context_desc& desc) {
            desc.sample_rate = long_cbr.sample_rate;
            desc.stream_block_size = 65536;
        },
        no_change);
    REQUIRE(range.ok());
    range.play_at(0.0);
    const std::vector<float> played = range.render(long_cbr.frames);
    // The longest silence, in frames. A call has 256.
    std::size_t longest = 0;
    std::size_t silent = 0;
    for (std::size_t frame = 2000; frame < long_cbr.frames; ++frame) {
        silent = std::abs(played[frame * 2]) < 1e-7F ? silent + 1 : 0;
        longest = std::max(longest, silent);
    }
    CHECK(longest >= damage / 20480 * 256);
    CHECK(longest <= ((damage / 16384) + 2) * 256);
    rkau_debug_counters counters{};
    counters.struct_size = sizeof(counters);
    CHECK(rkau_debug_get_counters(range.context, &counters) == RKAU_OK);
    CHECK(counters.stream_underruns == 0);
}

TEST_CASE("a cut MP3 stream loops over all frames that it has") {
    for (const Mp3Input& input : {long_cbr, long_vbr}) {
        const std::string bytes = golden_bytes(input.name);
        const std::string headless = bytes.substr(header_frame_size(bytes));
        std::string damaged = headless;
        damaged.replace(20000, 300, 300, '\0');
        for (const std::string& cut : {
                 without_end(bytes),
                 without_end(headless),
                 damaged,
                 headless,
                 bytes + std::string(100, '\0'),
             }) {
            const std::vector<float> whole = all_frames(input, cut);
            CHECK(whole.size() / 2 > 150000);
            check_loop_of(input, cut, whole, {.start = 0, .end = 0});
            check_loop_of(input, cut, whole, {.start = 100000, .end = 0});
        }
    }
}

TEST_CASE("a loop end after the end of an MP3 stream is the end of its sound") {
    // The loop end is in the silence of the encoder. With other bytes at the end
    // of the file, only a count tells that.
    constexpr PlayedLoop loop{.start = 60000, .end = 221000};
    for (const Mp3Input& input : {long_cbr, long_vbr}) {
        const std::string bytes = golden_bytes(input.name) + std::string(100, '\0');
        const std::vector<float> whole = all_frames(input, bytes);
        CHECK(whole.size() / 2 == input.frames);
        const StreamContext range(input, bytes, loop_keys(loop));
        REQUIRE(range.ok());
        range.play_at(0.0);
        CHECK(max_difference(
                  range.render(240000),
                  played_part(whole, 0, 240000, {.start = loop.start, .end = input.frames})) <
              range_tolerance);
    }
}

TEST_CASE("a long MP3 stream with a variable bit rate loops at the exact frames") {
    // The table of the sound has 512 places, and this file has more MP3 frames.
    const std::string bytes = golden_bytes(long_vbr.name);
    const std::string audio = bytes.substr(header_frame_size(bytes));
    std::string longer;
    for (int part = 0; part < 6; ++part) {
        longer += audio;
    }
    Mp3Input input = long_vbr;
    input.frames *= 6;
    const std::vector<float> whole = all_frames(input, longer);
    CHECK(whole.size() / 2 > std::size_t{1100} * 1152);
    for (const std::size_t start : {5000U, 400001U, 900002U}) {
        check_loop_of(input, longer, whole, {.start = start, .end = start + 300000});
    }
}

TEST_CASE("a looped MP3 stream with no whole frame ends, and does not read for ever") {
    // The headers of the frames are right, and what follows them is broken.
    std::string bytes = golden_bytes(long_cbr.name);
    bytes = bytes.substr(header_frame_size(bytes));
    const std::string head = bytes.substr(0, 2);
    std::string broken = bytes;
    for (std::size_t place = 0; place != std::string::npos; place = bytes.find(head, place + 200)) {
        broken.replace(place + 4, 17, 17, '\xFF');
    }
    for (const std::string_view settings : {
             "loop = true",
             "loop = true\nloop_start = 60000",
             "loop = true\nloop_end = 90000",
             "loop = true\nloop_start = 30000\nloop_end = 90000",
         }) {
        const StreamContext range(long_cbr, broken, settings);
        REQUIRE(range.ok());
        range.host.streams.record_reads();
        const rkau_instance instance = range.play_at(0.0);
        CHECK(peak(range.render(48000)) == 0.0F);
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(range.host.streams.open_streams() == 0);
        CHECK(bytes_read(range, 0) < 3 * broken.size());
        CHECK(range.host.streams.errors() == 0);
    }
}

TEST_CASE("an MP3 stream with a section of music loops by bars, with each length of the file") {
    // 3 bars are 0.45 seconds, and 40 bars are 6 seconds, longer than the file.
    const std::string cbr = golden_bytes(long_cbr.name);
    const std::string vbr = golden_bytes(long_vbr.name);
    for (const std::string& bytes :
         {cbr, cbr.substr(header_frame_size(cbr)), vbr, vbr.substr(header_frame_size(vbr))}) {
        for (const int bars : {3, 40}) {
            const auto play = [&](std::string_view mode) {
                MusicContext context(small_blocks);
                context.host.streams.set_mode(MemoryStreams::Mode::deferred);
                context.add("music", bytes);
                context.start("[music.fight]\nbpm = 400\nbeats_per_bar = 1\n" + load_key(mode) +
                              "[music.fight.sections.calm]\nbars = " + std::to_string(bars) +
                              "\nlayers = [{ sound = 'music' }]\n");
                std::vector<float> samples = context.render(620000);
                // The first frame between two frames of the sound file: before
                // frame 0, a decoded loop has its last frame, and a stream has
                // silence.
                samples[1] = 0.0F;
                return samples;
            };
            CHECK(max_difference(play("stream"), play("decoded")) < 1e-5F);
        }
    }
}

TEST_CASE("a damaged MP3 stream as long as its section of music stays on the bar") {
    // 5 bars of one second are the sound. Some frames are missing in it.
    for (const Mp3Input& input : {long_cbr, long_vbr}) {
        std::string damaged = golden_bytes(input.name);
        damaged.replace(20000, 300, 300, '\0');
        const auto play = [&](std::string_view mode) {
            MusicContext context(small_blocks);
            context.host.streams.set_mode(MemoryStreams::Mode::deferred);
            context.add("music", damaged);
            context.start("[music.fight]\nbpm = 60\nbeats_per_bar = 1\n" + load_key(mode) +
                          "[music.fight.sections.calm]\nbars = 5\n"
                          "layers = [{ sound = 'music' }]\n");
            std::vector<float> samples = context.render(620000);
            samples[1] = 0.0F;
            return samples;
        };
        CHECK(max_difference(play("stream"), play("compressed")) < 1e-5F);
    }
}

TEST_CASE("an MP3 stream that counts its frames warns once about its loop points") {
    const StreamContext range(long_vbr, "loop = true\nloop_start = 100000\nloop_end = 900000");
    REQUIRE(range.ok());
    range.play_at(0.0);
    const std::string text = range.host.diagnostics.text();
    CHECK(text.contains("a loop end after its last frame"));
    CHECK(std::ranges::count(text, '\n') == 1);
}

TEST_CASE("an MP3 stream that cannot play gives a warning that names the file") {
    const std::string music = golden_bytes(music_cbr.name);
    const auto warning_of = [](const std::string& bytes, std::uint32_t decoder_memory) {
        const RangeContext range(
            "sound.mp3", bytes, "load = 'stream'",
            [&](rkau_context_desc& desc) { desc.decoder_memory_size = decoder_memory; }, no_change);
        CHECK(range.state(range.play_at(0.0)) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(range.host.streams.open_streams() == 0);
        return range.host.diagnostics.text();
    };
    const std::string silent = warning_of(id3v2_tag(5000), 0);
    CHECK(silent.contains("sound.mp3"));
    CHECK(silent.contains("has no audio"));
    // Also when the ring does not have the whole file.
    CHECK(warning_of(id3v2_tag(5000, 100) + std::string(400000, '\x55'), 0) == silent);
    const std::string small = warning_of(music, RKAU_MIN_DECODER_MEMORY_SIZE);
    CHECK(small.contains("sound.mp3"));
    CHECK(small.contains("decoder_memory_size"));
}

TEST_CASE("the audio callback allocates no memory while an MP3 stream starts, loops and ends") {
    for (const Mp3Input& input : {long_cbr, long_vbr}) {
        const StreamContext range(input, loop_keys(counted_loop));
        REQUIRE(range.ok());
        const std::size_t host_allocations = range.host.allocator.total_allocations();
        const rkau_instance instance = range.play_at(0.0);
        std::vector<float> samples(std::size_t{2} * 256);
        for (int block = 0; block < 1500; ++block) {
            if (block == 1000) {
                CHECK(rkau_instance_end_loop(range.context, instance) == RKAU_OK);
            }
            const std::size_t heap_allocations = rakit::test::global_new_calls();
            rkau_context_render(range.context, samples.data(), 256);
            CHECK(rakit::test::global_new_calls() == heap_allocations);
            range.update();
        }
        CHECK(range.state(instance) == RKAU_INSTANCE_STATE_ENDED);
        CHECK(range.host.allocator.total_allocations() == host_allocations);
    }
}
