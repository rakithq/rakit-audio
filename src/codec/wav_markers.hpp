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
};

// The bytes of the marker chunks of a file, without their chunk headers.
struct WavMarkerChunks {
    std::string_view cue;
    // The sub-chunks of the LIST "adtl" chunk, after the list type.
    std::string_view labels;
};

// Finds the marker chunks in `chunks`, which holds RIFF chunks one after the
// other, such as the bytes of a WAV file after its 12-byte RIFF header. It
// stops at a chunk that goes past the end of `chunks`. It keeps the chunks
// that it found in `out`, so that a second call can add the chunks of
// another part of the same file.
void find_wav_marker_chunks(std::string_view chunks, WavMarkerChunks& out) noexcept;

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
