#pragma once

#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstring>
#include <expected>
#include <string_view>

namespace rakit::audio {

// Text in memory from the host allocator. It has no destructor, so that a list
// can hold it: its owner releases it.
struct OwnedText {
    char* data = nullptr;
    std::size_t size = 0;

    [[nodiscard]] std::string_view view() const noexcept { return {data, size}; }

    // A copy of `text` with the tag of the event files.
    [[nodiscard]] static std::expected<OwnedText, Error> copy(const HostAllocator& allocator,
                                                              std::string_view text) noexcept {
        if (text.empty()) {
            return OwnedText{};
        }
        const std::expected<char*, Error> memory =
            allocator.allocate_array<char>(text.size(), RKAU_MEMORY_TAG_EVENT);
        if (!memory) {
            return std::unexpected(memory.error());
        }
        std::memcpy(*memory, text.data(), text.size());
        return OwnedText{.data = *memory, .size = text.size()};
    }

    void release(const HostAllocator& allocator) noexcept {
        if (data != nullptr) {
            allocator.deallocate_array(data, size, RKAU_MEMORY_TAG_EVENT);
            *this = OwnedText{};
        }
    }
};

} // namespace rakit::audio
