// The names of the buses or the snapshots of a mix, with the ids that the
// game uses for them (docs/adr/0017-hot-reload.md). A name stays here when a
// changed mix file does not have it any more, so that its id works again when
// the name is back.
#pragma once

#include "core/array.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/name_index.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

class MixNames {
  public:
    // No name, and no index.
    static constexpr std::uint32_t none = 0xFFFFFFFFU;

    struct Name {
        char* text = nullptr;
        std::size_t size = 0;
        // The index of the bus or the snapshot in the mix of now, or `none`
        // when the mix file does not have the name.
        std::uint32_t index = none;
        // What the game set: the pause of the bus, or that the snapshot is
        // active.
        bool paused_or_active = false;
        // The player volume that the game set for the bus, as a gain.
        float player_volume = 1.0F;

        [[nodiscard]] std::string_view view() const noexcept { return {text, size}; }
    };

    explicit MixNames(const HostAllocator& allocator) noexcept
        : allocator_(allocator), names_(allocator, RKAU_MEMORY_TAG_MIX),
          index_(allocator, RKAU_MEMORY_TAG_MIX, NameOf{.names = &names_}) {}
    ~MixNames() { undo(0); }
    MixNames(const MixNames&) = delete;
    MixNames& operator=(const MixNames&) = delete;
    MixNames(MixNames&&) = delete;
    MixNames& operator=(MixNames&&) = delete;

    [[nodiscard]] std::size_t size() const noexcept { return names_.size(); }
    [[nodiscard]] Name& operator[](std::size_t number) noexcept { return names_[number]; }
    [[nodiscard]] const Name& operator[](std::size_t number) const noexcept {
        return names_[number];
    }

    // The number of `name`, also when the mix of now does not have it, or
    // `none`.
    [[nodiscard]] std::uint32_t find(std::string_view name) const noexcept {
        const std::uint32_t found = index_.find(name);
        return found == decltype(index_)::not_found ? none : found;
    }

    // Adds the name of each one of `definitions` that is new, in their order.
    // On failure, some names can be there: undo() removes them.
    template <class Definition>
    [[nodiscard]] std::expected<void, Error> add(std::span<const Definition> definitions) noexcept {
        if (const std::expected<void, Error> reserved = reserve_more(definitions.size());
            !reserved) {
            return reserved;
        }
        for (const Definition& definition : definitions) {
            if (find(definition.name) != none) {
                continue;
            }
            if (const std::expected<void, Error> added = add_new(definition.name); !added) {
                return added;
            }
        }
        return {};
    }

    // Removes the names after the first `size`. With none left, gives the
    // memory of the lists back too.
    void undo(std::size_t size) noexcept;

  private:
    struct NameOf {
        const Array<Name>* names;
        std::string_view operator()(std::uint32_t position) const noexcept {
            return (*names)[position].view();
        }
    };

    [[nodiscard]] std::expected<void, Error> reserve_more(std::size_t count) noexcept;
    // Adds a name that has room in the list and the index.
    [[nodiscard]] std::expected<void, Error> add_new(std::string_view name) noexcept;

    HostAllocator allocator_;
    Array<Name> names_;
    NameIndex<NameOf> index_;
};

} // namespace rakit::audio
