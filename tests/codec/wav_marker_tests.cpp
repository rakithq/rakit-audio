// Tests of the WAV decoder module for markers: file bytes in, markers out.
#include "codec/wav_markers.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "test_host.hpp"
#include "wav_bytes.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

using rakit::audio::Error;
using rakit::audio::HostAllocator;
using rakit::audio::codec::read_wav_markers;
using rakit::audio::codec::WavMarker;
using rakit::audio::codec::WavMarkers;
using rakit::test::append_u32;
using rakit::test::CountingAllocator;
using rakit::test::make_wav;
using rakit::test::WavSpec;

namespace {

constexpr rkau_memory_tag sound_tag = 3;

struct CuePoint {
    std::uint32_t id = 0;
    std::uint32_t position = 0;
};

std::string chunk(std::string_view chunk_id, std::string_view body) {
    std::string bytes(chunk_id);
    append_u32(bytes, static_cast<std::uint32_t>(body.size()));
    bytes += body;
    if (body.size() % 2 != 0) {
        bytes += '\0';
    }
    return bytes;
}

// A "cue " chunk. The sample offset holds the position; the other position
// fields hold a value that no test uses.
std::string cue_chunk(const std::vector<CuePoint>& points) {
    std::string body;
    append_u32(body, static_cast<std::uint32_t>(points.size()));
    for (const CuePoint& point : points) {
        append_u32(body, point.id);
        append_u32(body, 999999);
        body += "data";
        append_u32(body, 0);
        append_u32(body, 0);
        append_u32(body, point.position);
    }
    return chunk("cue ", body);
}

// A "labl" sub-chunk: the cue id and the name with a null character.
std::string label(std::uint32_t cue_id, std::string_view name) {
    std::string body;
    append_u32(body, cue_id);
    body += name;
    body += '\0';
    return chunk("labl", body);
}

// An "ltxt" sub-chunk: a region of `length` frames.
std::string region(std::uint32_t cue_id, std::uint32_t length) {
    std::string body;
    append_u32(body, cue_id);
    append_u32(body, length);
    body += "rgn ";
    body += std::string(8, '\0');
    return chunk("ltxt", body);
}

std::string adtl_list(std::string_view sub_chunks) {
    return chunk("LIST", "adtl" + std::string(sub_chunks));
}

// A mono WAV file of `frames` frames with `chunks` after its data chunk.
std::string wav_with(std::size_t frames, std::string_view chunks) {
    std::string bytes = make_wav(WavSpec(), std::vector<double>(frames, 0.25));
    bytes += chunks;
    rakit::test::set_riff_size(bytes);
    return bytes;
}

struct Seen {
    std::uint32_t id = 0;
    std::uint32_t position = 0;
    std::uint32_t length = 0;
    std::string name;

    bool operator==(const Seen&) const = default;
};

std::vector<Seen> seen(const WavMarkers& markers) {
    std::vector<Seen> out;
    for (const WavMarker& marker : markers.markers()) {
        out.push_back(Seen{
            .id = marker.id,
            .position = marker.position,
            .length = marker.length,
            .name = std::string(marker.name),
        });
        // Each name has a null character after it.
        CHECK(std::string_view(marker.name.data(), marker.name.size() + 1).back() == '\0');
    }
    return out;
}

std::expected<WavMarkers, Error> read(CountingAllocator& allocator, const std::string& bytes,
                                      std::uint64_t frame_count) {
    const rkau_allocator callbacks = allocator.interface();
    return read_wav_markers(bytes, frame_count, HostAllocator(callbacks), sound_tag);
}

} // namespace

TEST_CASE("wav markers come from cue points with their labels, in play order") {
    CountingAllocator allocator;
    {
        const std::string bytes =
            wav_with(100, cue_chunk({
                              {.id = 7, .position = 60},
                              {.id = 2, .position = 10},
                              {.id = 9, .position = 60},
                          }) + adtl_list(label(9, "nine") + label(7, "seven") + label(2, "two")));
        const auto markers = read(allocator, bytes, 100);
        REQUIRE(markers.has_value());
        const std::vector<Seen> wanted{
            {.id = 2, .position = 10, .length = 0, .name = "two"},
            {.id = 7, .position = 60, .length = 0, .name = "seven"},
            {.id = 9, .position = 60, .length = 0, .name = "nine"},
        };
        CHECK(seen(*markers) == wanted);
        CHECK(allocator.live_allocations(sound_tag) > 0);
    }
    CHECK(allocator.live_allocations() == 0);
    CHECK(allocator.errors() == 0);
}

TEST_CASE("wav markers with an ltxt sub-chunk are regions with a length") {
    CountingAllocator allocator;
    const std::string bytes =
        wav_with(100, cue_chunk({{.id = 1, .position = 20}, {.id = 2, .position = 30}}) +
                          adtl_list(label(1, "line") + region(1, 50) + region(5, 10)));
    const auto markers = read(allocator, bytes, 100);
    REQUIRE(markers.has_value());
    const std::vector<Seen> wanted{
        {.id = 1, .position = 20, .length = 50, .name = "line"},
        {.id = 2, .position = 30, .length = 0, .name = ""},
    };
    CHECK(seen(*markers) == wanted);
}

TEST_CASE("wav markers after the last frame are not used, and one at the end is") {
    CountingAllocator allocator;
    const std::string bytes = wav_with(100, cue_chunk({
                                                {.id = 1, .position = 101},
                                                {.id = 2, .position = 100},
                                                {.id = 3, .position = 4000000000U},
                                            }));
    const auto markers = read(allocator, bytes, 100);
    REQUIRE(markers.has_value());
    const std::vector<Seen> wanted{{.id = 2, .position = 100, .length = 0, .name = ""}};
    CHECK(seen(*markers) == wanted);
    CHECK(markers->problems().after_end == 2);
    CHECK(markers->problems().cut_regions == 0);
}

TEST_CASE("wav marker regions that go past the last frame end at the last frame") {
    CountingAllocator allocator;
    const std::string bytes =
        wav_with(100, cue_chunk({
                          {.id = 1, .position = 90},
                          {.id = 2, .position = 50},
                          {.id = 3, .position = 100},
                      }) + adtl_list(region(1, 11) + region(2, 50) + region(3, 4000000000U)));
    const auto markers = read(allocator, bytes, 100);
    REQUIRE(markers.has_value());
    const std::vector<Seen> wanted{
        {.id = 2, .position = 50, .length = 50, .name = ""},
        {.id = 1, .position = 90, .length = 10, .name = ""},
        {.id = 3, .position = 100, .length = 0, .name = ""},
    };
    CHECK(seen(*markers) == wanted);
    CHECK(markers->problems().cut_regions == 2);
    CHECK(markers->problems().after_end == 0);
}

TEST_CASE("wav marker names that are not UTF-8 become empty") {
    CountingAllocator allocator;
    const std::string bytes = wav_with(
        100,
        cue_chunk(
            {{.id = 1, .position = 10}, {.id = 2, .position = 20}, {.id = 3, .position = 30}}) +
            adtl_list(label(1, "caf\xC3\xA9") + label(2, "bad\xC3") + label(3, "\xED\xA0\x80")));
    const auto markers = read(allocator, bytes, 100);
    REQUIRE(markers.has_value());
    const std::vector<Seen> wanted{
        {.id = 1, .position = 10, .length = 0, .name = "caf\xC3\xA9"},
        {.id = 2, .position = 20, .length = 0, .name = ""},
        {.id = 3, .position = 30, .length = 0, .name = ""},
    };
    CHECK(seen(*markers) == wanted);
    CHECK(markers->problems().bad_names == 2);
}

TEST_CASE("wav markers come from chunks before and after the data chunk") {
    CountingAllocator allocator;
    // The cue chunk before the data chunk claims 5 points and has 2.
    std::string cue = cue_chunk({{.id = 1, .position = 10}, {.id = 2, .position = 20}});
    cue[8] = 5;
    std::string bytes =
        wav_with(100, adtl_list(label(1, "first") + label(1, "second") + label(4, "no point")));
    const std::size_t data = bytes.find("data");
    bytes.insert(data, cue);
    const auto markers = read(allocator, bytes, 100);
    REQUIRE(markers.has_value());
    const std::vector<Seen> wanted{
        {.id = 1, .position = 10, .length = 0, .name = "first"},
        {.id = 2, .position = 20, .length = 0, .name = ""},
    };
    CHECK(seen(*markers) == wanted);
}

TEST_CASE("wav marker chunks come from two parts of a file, and a cut chunk is not used") {
    using rakit::audio::codec::find_wav_marker_chunks;
    using rakit::audio::codec::make_wav_markers;
    using rakit::audio::codec::WavMarkerChunks;
    const std::string cue = cue_chunk({{.id = 3, .position = 30}});
    const std::string names = adtl_list(label(3, "three"));
    WavMarkerChunks chunks;
    find_wav_marker_chunks(cue, chunks);
    // A part that ends inside a chunk: the cut chunk is not used.
    find_wav_marker_chunks(std::string_view(names).substr(0, names.size() - 2), chunks);
    CHECK(chunks.labels.empty());
    find_wav_marker_chunks(names, chunks);
    CountingAllocator allocator;
    const rkau_allocator callbacks = allocator.interface();
    const auto markers = make_wav_markers(chunks, 100, HostAllocator(callbacks), sound_tag, 10);
    REQUIRE(markers.has_value());
    const std::vector<Seen> wanted{{.id = 3, .position = 30, .length = 0, .name = "three"}};
    CHECK(seen(*markers) == wanted);
}

TEST_CASE("wav markers fail with out of memory at each allocation and leak nothing") {
    const std::string bytes =
        wav_with(100, cue_chunk({{.id = 1, .position = 10}, {.id = 2, .position = 20}}) +
                          adtl_list(label(1, "one") + region(2, 5)));
    std::size_t allocations = 0;
    {
        CountingAllocator allocator;
        REQUIRE(read(allocator, bytes, 100).has_value());
        allocations = allocator.total_allocations();
    }
    REQUIRE(allocations > 0);
    for (std::size_t fail = 0; fail < allocations; ++fail) {
        CountingAllocator allocator;
        allocator.fail_after(fail);
        const auto markers = read(allocator, bytes, 100);
        REQUIRE(!markers.has_value());
        CHECK(markers.error() == Error::out_of_memory);
        CHECK(allocator.live_allocations() == 0);
    }
}

TEST_CASE("wav markers use the first cue chunk and the first adtl list of a file") {
    CountingAllocator allocator;
    const std::string bytes =
        wav_with(100, cue_chunk({{.id = 1, .position = 10}}) + adtl_list(label(1, "first")) +
                          cue_chunk({{.id = 1, .position = 50}, {.id = 2, .position = 60}}) +
                          adtl_list(label(1, "second")));
    const auto markers = read(allocator, bytes, 100);
    REQUIRE(markers.has_value());
    const std::vector<Seen> wanted{{.id = 1, .position = 10, .length = 0, .name = "first"}};
    CHECK(seen(*markers) == wanted);
}

TEST_CASE("wav markers of a file with no cue points allocate nothing") {
    CountingAllocator allocator;
    const std::string bytes =
        wav_with(100, cue_chunk({}) + adtl_list(label(1, "no point") + region(1, 5)));
    const auto markers = read(allocator, bytes, 100);
    REQUIRE(markers.has_value());
    CHECK(markers->markers().empty());
    CHECK(allocator.total_allocations() == 0);
}

TEST_CASE("wav markers use only the cue points that the cue chunk counts") {
    CountingAllocator allocator;
    std::string cue = cue_chunk({{.id = 1, .position = 10}, {.id = 2, .position = 20}});
    cue[8] = 1;
    const auto markers = read(allocator, wav_with(100, cue), 100);
    REQUIRE(markers.has_value());
    const std::vector<Seen> wanted{{.id = 1, .position = 10, .length = 0, .name = ""}};
    CHECK(seen(*markers) == wanted);
}

TEST_CASE("wav markers above the limit are the last ones in play order") {
    using rakit::audio::codec::find_wav_marker_chunks;
    using rakit::audio::codec::make_wav_markers;
    using rakit::audio::codec::WavMarkerChunks;
    const std::string bytes =
        cue_chunk(
            {{.id = 1, .position = 30}, {.id = 2, .position = 10}, {.id = 3, .position = 20}}) +
        adtl_list(label(1, "\xFF") + label(3, "three"));
    WavMarkerChunks chunks;
    find_wav_marker_chunks(bytes, chunks);
    CountingAllocator allocator;
    const rkau_allocator callbacks = allocator.interface();
    const auto markers = make_wav_markers(chunks, 100, HostAllocator(callbacks), sound_tag, 2);
    REQUIRE(markers.has_value());
    const std::vector<Seen> wanted{
        {.id = 2, .position = 10, .length = 0, .name = ""},
        {.id = 3, .position = 20, .length = 0, .name = "three"},
    };
    CHECK(seen(*markers) == wanted);
    CHECK(markers->problems().over_limit == 1);
    // The name of a marker that is not used is no problem.
    CHECK(markers->problems().bad_names == 0);
}

TEST_CASE("wav markers count a marker chunk that goes past the end of the bytes") {
    CountingAllocator allocator;
    // A cue chunk that the end of the file cuts: no markers, one problem.
    std::string cut = wav_with(100, cue_chunk({{.id = 1, .position = 10}}));
    cut.resize(cut.size() - 4);
    rakit::test::set_riff_size(cut);
    const auto cut_markers = read(allocator, cut, 100);
    REQUIRE(cut_markers.has_value());
    CHECK(cut_markers->markers().empty());
    CHECK(cut_markers->problems().cut_chunks == 1);
    // A data chunk that claims more bytes than the file has, and another
    // chunk that goes past the end, are no problem.
    std::string short_data = make_wav(WavSpec(), std::vector<double>(100, 0.25));
    short_data.resize(short_data.size() - 10);
    const auto data_markers = read(allocator, short_data, 95);
    REQUIRE(data_markers.has_value());
    CHECK(data_markers->problems().cut_chunks == 0);
    // A tag chunk that claims 65535 bytes.
    const std::string tag = wav_with(100, cue_chunk({{.id = 1, .position = 10}}) +
                                              std::string("id3 \xFF\xFF\x00\x00", 8));
    const auto tag_markers = read(allocator, tag, 100);
    REQUIRE(tag_markers.has_value());
    CHECK(tag_markers->markers().size() == 1);
    CHECK(tag_markers->problems().cut_chunks == 0);
}
