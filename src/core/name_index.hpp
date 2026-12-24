#pragma once

#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

// The hash of a name: FNV-1a, then `seed`, then the SplitMix64 finalizer, so
// that similar names have very different hashes.
[[nodiscard]] inline std::uint64_t hash_name(std::string_view name,
                                             std::uint64_t seed = 0) noexcept {
    constexpr std::uint64_t fnv_offset = 0xCBF29CE484222325U;
    constexpr std::uint64_t fnv_prime = 0x100000001B3U;
    constexpr std::uint64_t mix_1 = 0xBF58476D1CE4E5B9U;
    constexpr std::uint64_t mix_2 = 0x94D049BB133111EBU;
    constexpr unsigned shift_1 = 30;
    constexpr unsigned shift_2 = 27;
    constexpr unsigned shift_3 = 31;
    std::uint64_t hash = fnv_offset;
    for (const char character : name) {
        hash = (hash ^ static_cast<unsigned char>(character)) * fnv_prime;
    }
    hash ^= seed;
    hash = (hash ^ (hash >> shift_1)) * mix_1;
    hash = (hash ^ (hash >> shift_2)) * mix_2;
    return hash ^ (hash >> shift_3);
}

// The slot of a name in a hash table with `mask` + 1 slots. The seed lets one
// table hold the names of many owners.
[[nodiscard]] inline std::size_t name_slot(std::string_view name, std::size_t mask,
                                           std::uint64_t seed = 0) noexcept {
    return static_cast<std::size_t>(hash_name(name, seed)) & mask;
}

// An index from names to the positions of a list, so that a search costs
// the same for each name, also in a long list. It keeps only positions:
// `name_of(position)` gives the name of a position in the list. When
// NameOf also has `seed(position)`, one index holds the names of many
// owners: a search finds a name with the seed of its owner.
template <class NameOf> class NameIndex {
  public:
    // The result of a search that finds nothing. A search cannot fail, so it
    // gives its value directly (coding-conventions.md, rule 4.5).
    static constexpr std::uint32_t not_found = 0xFFFFFFFFU;

    NameIndex(const HostAllocator& allocator, rkau_memory_tag tag, NameOf name_of) noexcept
        : allocator_(allocator), tag_(tag), name_of_(name_of) {}
    ~NameIndex() { release(); }
    NameIndex(const NameIndex&) = delete;
    NameIndex& operator=(const NameIndex&) = delete;
    NameIndex(NameIndex&&) = delete;
    NameIndex& operator=(NameIndex&&) = delete;

    // The position with `name` (and `seed`), or not_found.
    [[nodiscard]] std::uint32_t find(std::string_view name, std::uint64_t seed = 0) const noexcept {
        if (slots_.empty()) {
            return not_found;
        }
        for (std::size_t index = name_slot(name, mask(), seed);; index = (index + 1) & mask()) {
            const std::uint32_t slot = slots_[index];
            if (slot == empty_slot) {
                return not_found;
            }
            if (seed_of(slot - 1) == seed && name_of_(slot - 1) == name) {
                return slot - 1;
            }
        }
    }

    // Makes room for positions 0 to `count` - 1, so that insert() cannot
    // fail. The index keeps positions 0 to `used` - 1.
    std::expected<void, Error> reserve(std::size_t count, std::size_t used) noexcept {
        // At most half of the slots are in use, so that a search ends soon.
        if (count * 2 <= slots_.size()) {
            return {};
        }
        constexpr std::size_t first_slot_count = 16;
        std::size_t slot_count = std::max(first_slot_count, slots_.size());
        while (count * 2 > slot_count) {
            slot_count *= 2;
        }
        const std::expected<std::uint32_t*, Error> memory =
            allocator_.allocate_array<std::uint32_t>(slot_count, tag_);
        if (!memory) {
            return std::unexpected(memory.error());
        }
        release();
        slots_ = std::span(*memory, slot_count);
        keep_first(used);
        return {};
    }

    // Adds `position`, which has a name that the index does not have yet.
    // Call reserve() first.
    void insert(std::uint32_t position) noexcept {
        std::size_t index = name_slot(name_of_(position), mask(), seed_of(position));
        while (slots_[index] != empty_slot) {
            index = (index + 1) & mask();
        }
        slots_[index] = position + 1;
    }

    // Keeps only positions 0 to `count` - 1, with no allocation, for a list
    // that lost the items after them.
    void keep_first(std::size_t count) noexcept {
        std::ranges::fill(slots_, empty_slot);
        for (std::size_t position = 0; position < count; ++position) {
            insert(static_cast<std::uint32_t>(position));
        }
    }

    // Gives the memory of the index back: it then has no positions.
    void release() noexcept {
        if (!slots_.empty()) {
            allocator_.deallocate_array(slots_.data(), slots_.size(), tag_);
            slots_ = {};
        }
    }

  private:
    // A slot holds a position plus 1, so that 0 is an empty slot.
    static constexpr std::uint32_t empty_slot = 0;

    [[nodiscard]] std::size_t mask() const noexcept { return slots_.size() - 1; }

    [[nodiscard]] std::uint64_t seed_of(std::uint32_t position) const noexcept {
        if constexpr (requires { name_of_.seed(position); }) {
            return name_of_.seed(position);
        } else {
            return 0;
        }
    }

    HostAllocator allocator_;
    rkau_memory_tag tag_;
    NameOf name_of_;
    std::span<std::uint32_t> slots_;
};

} // namespace rakit::audio
