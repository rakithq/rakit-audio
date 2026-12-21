// Tests of the reader of loop points in sound files: file bytes in, loop
// points out.
#include "codec/file_loop.hpp"
#include "core/loop_points.hpp"
#include "rakit_test.hpp"
#include "wav_bytes.hpp"
#include "wav_chunks.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using rakit::audio::LoopPoints;
using rakit::audio::codec::read_smpl_loop;
using rakit::audio::codec::read_vorbis_loop;
using rakit::test::append_u32;
using rakit::test::loop_chunk;
using rakit::test::SampleLoop;

namespace {

// "START-END" of `points`.
std::string text_of(const LoopPoints& points) {
    return std::to_string(points.start) + "-" + std::to_string(points.end);
}

// The loop of a "smpl" chunk with `loops`, whose last `cut` bytes are missing.
std::string smpl_loop(const std::vector<SampleLoop>& loops, std::size_t cut = 0) {
    constexpr std::size_t chunk_header_size = 8;
    const std::string chunk = loop_chunk(loops);
    const std::string_view body = std::string_view(chunk).substr(chunk_header_size);
    return text_of(read_smpl_loop(body.substr(0, body.size() - cut)));
}

// An Ogg page with `segments` segments of `packets`, one after the other.
void append_page(std::string& file, std::string_view sizes, std::string_view body) {
    file += "OggS";
    file += std::string(22, '\0');
    file += static_cast<char>(sizes.size());
    file += sizes;
    file += body;
}

// The start of an Ogg Vorbis file with `comments`. A page has at most
// `page_segments` segments of the comment packet.
std::string vorbis_start(const std::vector<std::string>& comments,
                         std::size_t page_segments = 255) {
    std::string file;
    append_page(file, "\x1e", std::string(30, 'i'));
    std::string packet = "\x03vorbis";
    append_u32(packet, 4);
    packet += "tool";
    append_u32(packet, static_cast<std::uint32_t>(comments.size()));
    for (const std::string& comment : comments) {
        append_u32(packet, static_cast<std::uint32_t>(comment.size()));
        packet += comment;
    }
    packet += '\x01';
    constexpr std::size_t full = 255;
    std::string sizes(packet.size() / full, '\xff');
    sizes += static_cast<char>(packet.size() % full);
    for (std::size_t first = 0; first < sizes.size(); first += page_segments) {
        append_page(file, std::string_view(sizes).substr(first, page_segments),
                    std::string_view(packet).substr(first * full, page_segments * full));
    }
    return file;
}

std::string vorbis_loop(const std::vector<std::string>& comments) {
    return text_of(read_vorbis_loop(vorbis_start(comments)));
}

} // namespace

TEST_CASE("the first forward loop of a smpl chunk is the loop, with its last frame in it") {
    CHECK(smpl_loop({{.type = 0, .start = 100, .last = 899}}) == "100-900");
    CHECK(smpl_loop({{.type = 1, .start = 1, .last = 2},
                     {.type = 0, .start = 100, .last = 899},
                     {.type = 0, .start = 5, .last = 6}}) == "100-900");
    CHECK(smpl_loop({{.type = 0, .start = 0, .last = 0xFFFFFFFF}}) == "0-4294967296");
}

TEST_CASE("a smpl chunk with no forward loop gives the whole sound") {
    CHECK(smpl_loop({}) == "0-0");
    CHECK(smpl_loop({{.type = 2, .start = 100, .last = 899}}) == "0-0");
    CHECK(smpl_loop({{.type = 0, .start = 0, .last = 0}}) == "0-0");
}

TEST_CASE("a smpl chunk that the end of its bytes cuts gives only its whole loops") {
    CHECK(smpl_loop({{.type = 0, .start = 100, .last = 899}}, 1) == "0-0");
    CHECK(smpl_loop({{.type = 0, .start = 100, .last = 899}}, 30) == "0-0");
    CHECK(smpl_loop({{.type = 0, .start = 100, .last = 899}, {.type = 0, .start = 1, .last = 2}},
                    1) == "100-900");
    CHECK(text_of(read_smpl_loop({})) == "0-0");
}

TEST_CASE("the comments of an Ogg Vorbis file give the loop") {
    CHECK(vorbis_loop({"TITLE=Town", "LOOPSTART=100", "LOOPLENGTH=800"}) == "100-900");
    CHECK(vorbis_loop({"LOOPSTART=100", "LOOPEND=900"}) == "100-900");
    CHECK(vorbis_loop({"LoopStart=0100", "looplength=800"}) == "100-900");
    CHECK(vorbis_loop({"LOOPSTART=100"}) == "100-0");
    // The length wins over the end, and the first comment over a second one.
    CHECK(vorbis_loop({"LOOPEND=5", "LOOPSTART=100", "LOOPLENGTH=800", "LOOPSTART=7"}) ==
          "100-900");
}

TEST_CASE("comments that are not frame numbers give no loop") {
    CHECK(vorbis_loop({}) == "0-0");
    CHECK(vorbis_loop({"TITLE=Town", "LOOP=100"}) == "0-0");
    CHECK(vorbis_loop({"LOOPSTART=", "LOOPSTART", "LOOPSTART=-1", "LOOPSTART=1.5", "LOOPSTART= 1",
                       "LOOPSTART=99999999999999999999", "LOOPSTARTS=1"}) == "0-0");
    CHECK(vorbis_loop({"LOOPSTART=" + std::string(60, '0') + "1"}) == "0-0");
}

TEST_CASE("the comments of an Ogg Vorbis file can go over many pages") {
    const std::string cover = "METADATA_BLOCK_PICTURE=" + std::string(70000, 'A');
    const std::vector<std::string> comments{cover, "LOOPSTART=100", "LOOPLENGTH=800"};
    CHECK(vorbis_loop(comments) == "100-900");
    // Pages of one and of three segments, so that a comment crosses their ends.
    for (std::size_t length = 230; length < 270; ++length) {
        const std::vector<std::string> split{
            "T=" + std::string(length, 'x'),
            "LOOPSTART=100",
            "LOOPLENGTH=800",
        };
        CHECK(text_of(read_vorbis_loop(vorbis_start(split, 1))) == "100-900");
        CHECK(text_of(read_vorbis_loop(vorbis_start(split, 3))) == "100-900");
    }
}

TEST_CASE("a broken start of an Ogg Vorbis file reads no byte after its end") {
    const std::string whole = vorbis_start({"LOOPSTART=100", "LOOPLENGTH=800"}, 1);
    for (std::size_t size = 0; size < whole.size(); ++size) {
        // A copy with its exact size, so that the sanitizers see a read past it.
        const std::vector<char> bytes(whole.begin(),
                                      whole.begin() + static_cast<std::ptrdiff_t>(size));
        const LoopPoints points = read_vorbis_loop(std::string_view(bytes.data(), bytes.size()));
        CHECK((points.start == 0 || points.start == 100));
    }
    // A size of a comment that is larger than the file.
    std::string file = vorbis_start({"LOOPSTART=100"});
    const std::size_t size_place = file.find("LOOPSTART") - 1;
    file[size_place] = '\xff';
    CHECK(text_of(read_vorbis_loop(file)) == "0-0");
}
