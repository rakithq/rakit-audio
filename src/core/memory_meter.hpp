#pragma once

#include "core/error.hpp"
#include "rakit_audio.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace rakit::audio {

// Counts the memory of a context for the debug tools. It sits between the
// library and the host allocator: the context gets the callbacks of a meter
// in place of the callbacks of the host, and the meter sends each call on to
// the host. So all memory of the context goes through it, also the memory of
// the plug-ins. Only the game thread allocates, so the counts need no atomic
// values.
class MemoryMeter {
  public:
    // The values of one memory tag, in bytes.
    struct Stats {
        std::uint64_t current = 0;
        std::uint64_t peak = 0;
    };

    // The number of memory tags: RKAU_MEMORY_TAG_CONTEXT to
    // RKAU_MEMORY_TAG_PLUGIN.
    static constexpr std::size_t tag_count = RKAU_MEMORY_TAG_PLUGIN + 1;

    // Makes a meter in memory from `host` and gives its callbacks. The
    // memory of the meter counts as RKAU_MEMORY_TAG_CONTEXT. Gives
    // Error::out_of_memory when the host has no memory, and
    // Error::invalid_argument when the host gives a block without the
    // alignment of the meter.
    static std::expected<rkau_allocator, Error> create(const rkau_allocator& host) noexcept;
    // Releases the meter of callbacks from create(). Call it after all other
    // memory of these callbacks is released.
    static void destroy(const rkau_allocator& callbacks) noexcept;
    // The meter of callbacks from create().
    static const MemoryMeter& of(const rkau_allocator& callbacks) noexcept;

    // The values of `tag`, which must be below tag_count.
    [[nodiscard]] Stats stats(rkau_memory_tag tag) const noexcept {
        return std::span<const Stats>(stats_)[tag];
    }

  private:
    explicit MemoryMeter(const rkau_allocator& host) noexcept : host_(host) {}

    static void* allocate(void* user_data, std::size_t size, std::size_t alignment,
                          rkau_memory_tag tag) noexcept;
    static void deallocate(void* user_data, void* memory, std::size_t size, std::size_t alignment,
                           rkau_memory_tag tag) noexcept;
    void add(rkau_memory_tag tag, std::size_t size) noexcept;
    void remove(rkau_memory_tag tag, std::size_t size) noexcept;

    rkau_allocator host_;
    std::array<Stats, tag_count> stats_{};
};

} // namespace rakit::audio
