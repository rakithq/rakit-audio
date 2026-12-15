// The markers of the sounds while they play: the points where a voice gives
// a marker notification, and the queue that takes them from the audio
// thread to the game thread.
#pragma once

#include "codec/wav_markers.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/spsc_queue.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>

namespace rakit::audio {

// A frame of a sound where a marker notification fires: the first frame of
// a marker.
struct MarkerPoint {
    std::uint64_t frame = 0;
    const codec::WavMarker* marker = nullptr;
};

// A marker that a voice reached, from the audio thread to the game thread.
struct MarkerReached {
    std::uint64_t instance = 0;
    const codec::WavMarker* marker = nullptr;
    std::uint32_t event = 0;
};

using MarkerQueue = SpscQueue<MarkerReached>;

// The marker points of a sound in play order, in memory from the host
// allocator. Their markers stay where they are while the points exist.
class MarkerPoints {
  public:
    MarkerPoints() noexcept = default;
    MarkerPoints(MarkerPoints&& other) noexcept
        : allocator_(other.allocator_), points_(std::exchange(other.points_, nullptr)),
          count_(std::exchange(other.count_, 0)) {}
    MarkerPoints& operator=(MarkerPoints&& other) noexcept {
        if (this != &other) {
            release();
            allocator_ = other.allocator_;
            points_ = std::exchange(other.points_, nullptr);
            count_ = std::exchange(other.count_, 0);
        }
        return *this;
    }
    MarkerPoints(const MarkerPoints&) = delete;
    MarkerPoints& operator=(const MarkerPoints&) = delete;
    ~MarkerPoints() { release(); }

    // The points of `markers`, with the tag RKAU_MEMORY_TAG_SOUND.
    [[nodiscard]] static std::expected<MarkerPoints, Error>
    make(const codec::WavMarkers& markers, const HostAllocator& allocator) noexcept {
        MarkerPoints result;
        result.allocator_ = allocator;
        const std::span<const codec::WavMarker> list = markers.markers();
        if (list.empty()) {
            return result;
        }
        const std::expected<MarkerPoint*, Error> points =
            allocator.allocate_array<MarkerPoint>(list.size(), RKAU_MEMORY_TAG_SOUND);
        if (!points) {
            return std::unexpected(points.error());
        }
        result.points_ = *points;
        result.count_ = list.size();
        for (std::size_t index = 0; index < list.size(); ++index) {
            result.points_[index] =
                MarkerPoint{.frame = list[index].position, .marker = &list[index]};
        }
        return result;
    }

    [[nodiscard]] std::span<const MarkerPoint> points() const noexcept { return {points_, count_}; }

  private:
    void release() noexcept {
        if (points_ != nullptr) {
            allocator_.deallocate_array(points_, count_, RKAU_MEMORY_TAG_SOUND);
            points_ = nullptr;
        }
    }

    HostAllocator allocator_{rkau_allocator{}};
    MarkerPoint* points_ = nullptr;
    std::size_t count_ = 0;
};

} // namespace rakit::audio
