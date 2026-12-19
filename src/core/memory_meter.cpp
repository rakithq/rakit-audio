#include "core/memory_meter.hpp"

#include "core/error.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <new>
#include <span>

namespace rakit::audio {

std::expected<rkau_allocator, Error> MemoryMeter::create(const rkau_allocator& host) noexcept {
    void* memory = host.allocate(host.user_data, sizeof(MemoryMeter), alignof(MemoryMeter),
                                 RKAU_MEMORY_TAG_CONTEXT);
    if (memory == nullptr) {
        return std::unexpected(Error::out_of_memory);
    }
    if (reinterpret_cast<std::uintptr_t>(memory) % alignof(MemoryMeter) != 0) {
        host.deallocate(host.user_data, memory, sizeof(MemoryMeter), alignof(MemoryMeter),
                        RKAU_MEMORY_TAG_CONTEXT);
        return std::unexpected(Error::invalid_argument);
    }
    auto* meter = ::new (memory) MemoryMeter(host);
    // The meter counts its own block, as the host allocator does.
    meter->add(RKAU_MEMORY_TAG_CONTEXT, sizeof(MemoryMeter));
    return rkau_allocator{
        .user_data = meter,
        .allocate = &MemoryMeter::allocate,
        .deallocate = &MemoryMeter::deallocate,
    };
}

void MemoryMeter::destroy(const rkau_allocator& callbacks) noexcept {
    auto* meter = static_cast<MemoryMeter*>(callbacks.user_data);
    const rkau_allocator host = meter->host_;
    meter->~MemoryMeter();
    host.deallocate(host.user_data, meter, sizeof(MemoryMeter), alignof(MemoryMeter),
                    RKAU_MEMORY_TAG_CONTEXT);
}

const MemoryMeter& MemoryMeter::of(const rkau_allocator& callbacks) noexcept {
    return *static_cast<const MemoryMeter*>(callbacks.user_data);
}

void* MemoryMeter::allocate(void* user_data, std::size_t size, std::size_t alignment,
                            rkau_memory_tag tag) noexcept {
    auto* meter = static_cast<MemoryMeter*>(user_data);
    void* memory = meter->host_.allocate(meter->host_.user_data, size, alignment, tag);
    if (memory != nullptr) {
        meter->add(tag, size);
    }
    return memory;
}

void MemoryMeter::deallocate(void* user_data, void* memory, std::size_t size, std::size_t alignment,
                             rkau_memory_tag tag) noexcept {
    auto* meter = static_cast<MemoryMeter*>(user_data);
    meter->remove(tag, size);
    meter->host_.deallocate(meter->host_.user_data, memory, size, alignment, tag);
}

void MemoryMeter::add(rkau_memory_tag tag, std::size_t size) noexcept {
    if (tag >= tag_count) {
        return;
    }
    Stats& stats = std::span<Stats>(stats_)[tag];
    stats.current += size;
    stats.peak = std::max(stats.peak, stats.current);
}

void MemoryMeter::remove(rkau_memory_tag tag, std::size_t size) noexcept {
    if (tag >= tag_count) {
        return;
    }
    std::span<Stats>(stats_)[tag].current -= size;
}

} // namespace rakit::audio
