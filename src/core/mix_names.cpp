#include "core/mix_names.hpp"

#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

namespace rakit::audio {

std::expected<void, Error> MixNames::reserve_more(std::size_t count) noexcept {
    if (const std::expected<void, Error> reserved = names_.reserve_more(count); !reserved) {
        return reserved;
    }
    return index_.reserve(names_.size() + count, names_.size());
}

std::expected<void, Error> MixNames::add_new(std::string_view name) noexcept {
    const std::expected<char*, Error> text =
        allocator_.allocate_array<char>(name.size(), RKAU_MEMORY_TAG_MIX);
    if (!text) {
        return std::unexpected(text.error());
    }
    name.copy(*text, name.size());
    const auto position = static_cast<std::uint32_t>(names_.size());
    names_.push_back_within_capacity(
        Name{.text = *text, .size = name.size(), .index = none, .paused_or_active = false});
    index_.insert(position);
    return {};
}

void MixNames::undo(std::size_t size) noexcept {
    for (std::size_t number = size; number < names_.size(); ++number) {
        allocator_.deallocate_array(names_[number].text, names_[number].size, RKAU_MEMORY_TAG_MIX);
    }
    names_.truncate(size);
    if (size == 0) {
        names_.reset();
        index_.release();
    } else {
        index_.keep_first(size);
    }
}

} // namespace rakit::audio
