// The names of the game parameters of all loaded events, and the value
// names of each named parameter, so that one id is for one name in all
// events (docs/adr/0012-game-parameters-curves-and-sound-sets.md).
#pragma once

#include "core/array.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/name_index.hpp"
#include "core/parameters.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

namespace rakit::audio {

// Only the game thread uses it.
class ParamNames {
  public:
    // The result of a search that finds nothing.
    static constexpr std::uint32_t not_found = 0xFFFFFFFFU;

    // The sizes of the lists at one time, for undo().
    struct Mark {
        std::size_t params = 0;
        std::size_t values = 0;
    };

    explicit ParamNames(const HostAllocator& allocator) noexcept;
    ~ParamNames();
    ParamNames(const ParamNames&) = delete;
    ParamNames& operator=(const ParamNames&) = delete;
    ParamNames(ParamNames&&) = delete;
    ParamNames& operator=(ParamNames&&) = delete;

    // The index of the parameter with `name`, or not_found.
    [[nodiscard]] std::uint32_t find(std::string_view name) const noexcept {
        return param_index_.find(name);
    }
    // The number of the value with `name` of the parameter with the index
    // `param`, or not_found.
    [[nodiscard]] std::uint32_t find_value(std::uint32_t param,
                                           std::string_view name) const noexcept;
    [[nodiscard]] std::size_t param_count() const noexcept { return params_.size(); }

    // Makes room for `params` more parameter names and `values` more value
    // names, so that add() and add_value() can fail only when a copy of a
    // name gets no memory.
    [[nodiscard]] std::expected<void, Error> reserve_more(std::size_t params,
                                                          std::size_t values) noexcept;
    // The index of the parameter with `name` and `kind`, which is added
    // when it is new. Gives Error::invalid_file when the name has the other
    // kind: one name has one kind in all events.
    [[nodiscard]] std::expected<std::uint32_t, Error> add(std::string_view name,
                                                          ParamKind kind) noexcept;
    // Gives the parameter `param` the other kind, when no event uses the old
    // one any more.
    void change_kind(std::uint32_t param, ParamKind kind) noexcept {
        params_[param].kind = kind;
        params_[param].kind_changed = !params_[param].kind_changed;
    }
    // The number of the value `name` of the parameter `param`, which is
    // added when it is new.
    [[nodiscard]] std::expected<std::uint32_t, Error> add_value(std::uint32_t param,
                                                                std::string_view name) noexcept;

    [[nodiscard]] Mark mark() noexcept;
    // Removes the names that were added after `mark`, the result of the last
    // mark(), and undoes the changes of kinds after it.
    void undo(const Mark& mark) noexcept;

  private:
    struct Name {
        char* text = nullptr;
        std::size_t size = 0;
        [[nodiscard]] std::string_view view() const noexcept { return {text, size}; }
    };
    struct Param {
        Name name;
        ParamKind kind = ParamKind::number;
        // The kind is not the one of the last mark().
        bool kind_changed = false;
        // The value names of the parameter so far.
        std::uint32_t value_count = 0;
    };
    struct Value {
        Name name;
        std::uint32_t param = 0;
        // The number of the value in its parameter.
        std::uint32_t number = 0;
    };
    struct ParamName {
        const Array<Param>* params;
        std::string_view operator()(std::uint32_t position) const noexcept {
            return (*params)[position].name.view();
        }
    };
    struct ValueName {
        const Array<Value>* values;
        std::string_view operator()(std::uint32_t position) const noexcept {
            return (*values)[position].name.view();
        }
        [[nodiscard]] std::uint64_t seed(std::uint32_t position) const noexcept {
            return (*values)[position].param;
        }
    };

    [[nodiscard]] std::expected<Name, Error> copy(std::string_view text) const noexcept;
    void release(Name& name) const noexcept;

    HostAllocator allocator_;
    Array<Param> params_;
    Array<Value> values_;
    NameIndex<ParamName> param_index_;
    NameIndex<ValueName> value_index_;
};

} // namespace rakit::audio
