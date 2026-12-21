// The markers of a WAV file: the points of its "cue " chunk, with the names
// ("labl") and region lengths ("ltxt") of its LIST "adtl" chunk.
#pragma once

#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio::codec {

// One marker of a sound file: a point, or a region with a length.
struct WavMarker {
    // The cue point id from the file.
    std::uint32_t id = 0;
    // The first frame of the marker.
    std::uint32_t position = 0;
    // The frames of a region, or 0 for a point.
    std::uint32_t length = 0;
    // The name in UTF-8, with a null character after it. Empty when the file
    // gives no name or a name that is not UTF-8.
    std::string_view name;
};

// What the markers of a file had that the author must know: each count is
// the markers that it changed.
struct WavMarkerProblems {
    // Markers after the last frame, which are not used.
    std::uint32_t after_end = 0;
    // Names that are not UTF-8, which became empty.
    std::uint32_t bad_names = 0;
    // Regions that went past the last frame, which end at the last frame
    // (or at the largest frame of 32 bits).
    std::uint32_t cut_regions = 0;
    // Markers above the limit of make_wav_markers(), which are not used.
    std::uint32_t over_limit = 0;
    // 1 when markers can be lost at a chunk that went past the end of the
    // bytes that the library read (find_wav_marker_chunks()).
    std::uint32_t cut_chunks = 0;
};

// Calls `report(text)` for each kind of problem in `problems`, in a fixed
// order, with a text for a warning that starts with "<the file> has ".
template <class Report>
void for_each_marker_problem(const WavMarkerProblems& problems, Report report) noexcept {
    if (problems.over_limit > 0) {
        report(
            std::string_view("more markers than max_stream_markers; the later ones are not used"));
    }
    if (problems.after_end > 0) {
        report(std::string_view("markers after its last frame; they are not used"));
    }
    if (problems.bad_names > 0) {
        report(std::string_view("marker names that are not UTF-8; the names are empty"));
    }
    if (problems.cut_regions > 0) {
        report(std::string_view("regions that go past its last frame; they end at the last frame"));
    }
    if (problems.cut_chunks > 0) {
        report(std::string_view("a chunk that goes past the bytes that the library reads; the "
                                "markers, names and regions in it and after it are not used"));
    }
}

// The bytes of the marker chunks of a file, without their chunk headers.
struct WavMarkerChunks {
    std::string_view cue;
    // The sub-chunks of the LIST "adtl" chunk, after the list type.
    std::string_view labels;
    // The body of the "smpl" chunk, which can have loop points
    // (codec/file_loop.hpp).
    std::string_view loops;
    // Markers can be lost at a chunk that went past the end of the bytes.
    bool cut = false;
};

// Finds the marker chunks in `chunks`, which holds RIFF chunks one after the
// other, such as the bytes of a WAV file after its 12-byte RIFF header, and
// that `bytes_after` more bytes of the file follow. It stops at a chunk that
// goes past the end of `chunks`, and marks the chunks as cut when markers
// can be lost there: a cut "cue " chunk or adtl list, or a chunk of the file
// that starts after the bytes that the walk read (after another cut chunk,
// or after a read that ends at a chunk boundary). It keeps the chunks that
// it found in `out`, so that a second call can add the chunks of another
// part of the same file.
void find_wav_marker_chunks(std::string_view chunks, WavMarkerChunks& out,
                            std::uint64_t bytes_after = 0) noexcept;

// Finds the marker chunks in `file_start`, the bytes of a WAV file from its
// start (find_wav_marker_chunks() after the RIFF header).
void find_wav_file_marker_chunks(std::string_view file_start, WavMarkerChunks& out) noexcept;

// The markers of a sound, in memory from the host allocator, in play order:
// by position, and markers at the same position in file order.
class WavMarkers {
  public:
    WavMarkers() noexcept = default;
    WavMarkers(WavMarkers&& other) noexcept;
    WavMarkers& operator=(WavMarkers&& other) noexcept;
    WavMarkers(const WavMarkers&) = delete;
    WavMarkers& operator=(const WavMarkers&) = delete;
    ~WavMarkers() { release(); }

    [[nodiscard]] std::span<const WavMarker> markers() const noexcept { return {markers_, count_}; }
    [[nodiscard]] const WavMarkerProblems& problems() const noexcept { return problems_; }

  private:
    friend std::expected<WavMarkers, Error> make_wav_markers(const WavMarkerChunks& chunks,
                                                             std::uint64_t frame_count,
                                                             const HostAllocator& allocator,
                                                             rkau_memory_tag tag,
                                                             std::size_t max_count) noexcept;
    void release() noexcept;

    HostAllocator allocator_{rkau_allocator{}};
    rkau_memory_tag tag_ = 0;
    WavMarker* markers_ = nullptr;
    std::size_t count_ = 0;
    char* names_ = nullptr;
    std::size_t names_size_ = 0;
    WavMarkerProblems problems_;
};

// Makes the markers of a sound of `frame_count` frames from its marker
// chunks, at most `max_count` of them: the first ones in play order. A
// marker at frame_count is at the end of the sound. Gives only
// Error::out_of_memory.
[[nodiscard]] std::expected<WavMarkers, Error> make_wav_markers(const WavMarkerChunks& chunks,
                                                                std::uint64_t frame_count,
                                                                const HostAllocator& allocator,
                                                                rkau_memory_tag tag,
                                                                std::size_t max_count) noexcept;

// The markers of the WAV file `bytes` of `frame_count` frames.
[[nodiscard]] std::expected<WavMarkers, Error> read_wav_markers(std::string_view bytes,
                                                                std::uint64_t frame_count,
                                                                const HostAllocator& allocator,
                                                                rkau_memory_tag tag) noexcept;

} // namespace rakit::audio::codec
