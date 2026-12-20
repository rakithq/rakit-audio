#include "core/param_names.hpp"

#include "core/array.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/name_index.hpp"
#include "core/parameters.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

namespace rakit::audio {

ParamNames::ParamNames(const HostAllocator& allocator) noexcept
    : allocator_(allocator), params_(allocator, RKAU_MEMORY_TAG_EVENT),
      values_(allocator, RKAU_MEMORY_TAG_EVENT),
      param_index_(allocator, RKAU_MEMORY_TAG_EVENT, ParamName{.params = &params_}),
      value_index_(allocator, RKAU_MEMORY_TAG_EVENT, ValueName{.values = &values_}) {}

ParamNames::~ParamNames() {
    undo(Mark());
}

std::uint32_t ParamNames::find_value(std::uint32_t param, std::string_view name) const noexcept {
    const std::uint32_t position = value_index_.find(name, param);
    return position == NameIndex<ValueName>::not_found ? not_found : values_[position].number;
}

std::expected<void, Error> ParamNames::reserve_more(std::size_t params,
                                                    std::size_t values) noexcept {
    if (const std::expected<void, Error> reserved = params_.reserve_more(params); !reserved) {
        return reserved;
    }
    if (const std::expected<void, Error> reserved = values_.reserve_more(values); !reserved) {
        return reserved;
    }
    if (const std::expected<void, Error> reserved =
            param_index_.reserve(params_.size() + params, params_.size());
        !reserved) {
        return reserved;
    }
    return value_index_.reserve(values_.size() + values, values_.size());
}

std::expected<std::uint32_t, Error> ParamNames::add(std::string_view name,
                                                    ParamKind kind) noexcept {
    const std::uint32_t found = find(name);
    if (found != not_found) {
        if (params_[found].kind != kind) {
            return std::unexpected(Error::invalid_file);
        }
        return found;
    }
    const std::expected<Name, Error> text = copy(name);
    if (!text) {
        return std::unexpected(text.error());
    }
    const auto position = static_cast<std::uint32_t>(params_.size());
    params_.push_back_within_capacity(
        Param{.name = *text, .kind = kind, .kind_changed = false, .value_count = 0});
    param_index_.insert(position);
    return position;
}

std::expected<std::uint32_t, Error> ParamNames::add_value(std::uint32_t param,
                                                          std::string_view name) noexcept {
    const std::uint32_t found = find_value(param, name);
    if (found != not_found) {
        return found;
    }
    const std::expected<Name, Error> text = copy(name);
    if (!text) {
        return std::unexpected(text.error());
    }
    const std::uint32_t number = params_[param].value_count++;
    const auto position = static_cast<std::uint32_t>(values_.size());
    values_.push_back_within_capacity(Value{.name = *text, .param = param, .number = number});
    value_index_.insert(position);
    return number;
}

ParamNames::Mark ParamNames::mark() noexcept {
    for (Param& param : params_.span()) {
        param.kind_changed = false;
    }
    return Mark{.params = params_.size(), .values = values_.size()};
}

void ParamNames::undo(const Mark& mark) noexcept {
    for (Param& param : params_.span()) {
        if (param.kind_changed) {
            param.kind = param.kind == ParamKind::number ? ParamKind::named : ParamKind::number;
            param.kind_changed = false;
        }
    }
    for (std::size_t index = mark.values; index < values_.size(); ++index) {
        --params_[values_[index].param].value_count;
        release(values_[index].name);
    }
    values_.truncate(mark.values);
    for (std::size_t index = mark.params; index < params_.size(); ++index) {
        release(params_[index].name);
    }
    params_.truncate(mark.params);
    param_index_.keep_first(mark.params);
    value_index_.keep_first(mark.values);
}

std::expected<ParamNames::Name, Error> ParamNames::copy(std::string_view text) const noexcept {
    const std::expected<char*, Error> memory =
        allocator_.allocate_array<char>(text.size(), RKAU_MEMORY_TAG_EVENT);
    if (!memory) {
        return std::unexpected(memory.error());
    }
    text.copy(*memory, text.size());
    return Name{.text = *memory, .size = text.size()};
}

void ParamNames::release(Name& name) const noexcept {
    allocator_.deallocate_array(name.text, name.size, RKAU_MEMORY_TAG_EVENT);
    name = Name();
}

} // namespace rakit::audio
