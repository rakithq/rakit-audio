#include "core/mix.hpp"

#include "core/array.hpp"
#include "core/bus_graph.hpp"
#include "core/bus_value.hpp"
#include "core/command_queue.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/mix_data.hpp"
#include "core/mix_names.hpp"
#include "core/plugins.hpp"
#include "data/mix_reader.hpp"
#include "data/toml.hpp"
#include "data/toml_file.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

Mix::Mix(const HostAllocator& allocator, std::uint32_t sample_rate, std::uint32_t channel_count,
         PluginRegistry& plugins) noexcept
    : allocator_(allocator), plugins_(&plugins),
      format_{
          .sample_rate = static_cast<double>(sample_rate),
          .channel_count = channel_count,
          .ramp_frames =
              std::max(std::uint32_t{1},
                       static_cast<std::uint32_t>(std::lround(bus_ramp_seconds * sample_rate))),
      },
      path_(allocator, RKAU_MEMORY_TAG_MIX), bus_names_(allocator), snapshot_names_(allocator),
      player_volume_ramp_frames_(std::max(
          std::uint32_t{1},
          static_cast<std::uint32_t>(std::lround(player_volume_ramp_seconds * sample_rate)))) {
    sent_player_volumes_.fill(1.0F);
}

Mix::~Mix() {
    if (data_ != sent_) {
        MixData::destroy(data_);
    }
    if (sent_ != nullptr) {
        MixData::destroy(sent_);
    }
    while (retired_ != nullptr) {
        MixData* const next = retired_->next();
        MixData::destroy(retired_);
        retired_ = next;
    }
}

std::expected<void, Error> Mix::load(std::string_view path, const rkau_file_interface& files,
                                     const DiagnosticSink& sink) noexcept {
    if (loaded() || files.load == nullptr) {
        return std::unexpected(Error::invalid_argument);
    }
    Array<char> kept_path(allocator_, RKAU_MEMORY_TAG_MIX);
    if (const std::expected<void, Error> reserved = kept_path.reserve(path.size()); !reserved) {
        return reserved;
    }
    kept_path.append_within_capacity(path);
    const std::expected<void, Error> made = load_data(path, files, sink);
    if (made) {
        path_.swap(kept_path);
    }
    return made;
}

std::expected<void, Error> Mix::load_data(std::string_view path, const rkau_file_interface& files,
                                          const DiagnosticSink& sink) noexcept {
    const std::expected<data::TomlDocument, Error> document =
        data::load_toml_file(path, files, allocator_, sink);
    if (!document) {
        return std::unexpected(document.error());
    }
    data::MixDefinition definition(allocator_, RKAU_MEMORY_TAG_TEMPORARY);
    if (const std::expected<void, Error> read = data::read_mix_file(
            document->root(), format_.sample_rate, plugins_->effect_types(), sink, definition);
        !read) {
        return read;
    }
    const std::size_t bus_name_count = bus_names_.size();
    const std::size_t snapshot_name_count = snapshot_names_.size();
    const std::expected<MixData*, Error> made =
        bus_names_.add(std::span<const data::BusDefinition>(definition.buses.span()))
            .and_then([&] noexcept {
                return snapshot_names_.add(
                    std::span<const data::SnapshotDefinition>(definition.snapshots.span()));
            })
            .and_then([&] noexcept {
                return MixData::create(allocator_, format_,
                                       MixData::Source{
                                           .definition = &definition,
                                           .bus_names = &bus_names_,
                                           .snapshot_names = &snapshot_names_,
                                           .sent = sent_,
                                           .last = data_,
                                           .effect_types = plugins_->effect_types(),
                                           .sink = &sink,
                                       });
            });
    if (!made) {
        bus_names_.undo(bus_name_count);
        snapshot_names_.undo(snapshot_name_count);
        return std::unexpected(made.error());
    }
    use(**made);
    return {};
}

void Mix::use(MixData& data) noexcept {
    MixData* const old = data_;
    if (old == nullptr) {
        // The master bus is the first one of each mix.
        MixNames::Name& master = bus_names_[data.bus_numbers()[0]];
        master.paused_or_active = master_paused_;
        master.player_volume = master_player_volume_;
    } else {
        data.map_buses(*old, moved_buses_);
        for (const std::uint32_t number : old->bus_numbers()) {
            bus_names_[number].index = MixNames::none;
        }
        for (const std::uint32_t number : old->snapshot_numbers()) {
            snapshot_names_[number].index = MixNames::none;
        }
    }
    for (std::uint32_t bus = 0; bus < data.bus_count(); ++bus) {
        bus_names_[data.bus_numbers()[bus]].index = bus;
    }
    for (std::uint32_t index = 0; index < data.snapshot_numbers().size(); ++index) {
        snapshot_names_[data.snapshot_numbers()[index]].index = index;
    }
    data_ = &data;
    if (old != nullptr && old != sent_) {
        // Its graph never went to the audio thread.
        MixData::destroy(old);
    }
    pauses_changed_ = true;
    find_paused_buses();
}

std::uint32_t Mix::bus_index(std::string_view name) const noexcept {
    if (!loaded()) {
        return name == data::master_bus_name ? 0 : no_bus;
    }
    const std::uint32_t number = bus_names_.find(name);
    return number == MixNames::none ? no_bus : bus_names_[number].index;
}

std::expected<std::uint32_t, Error> Mix::find(std::string_view name) const noexcept {
    if (bus_index(name) == no_bus) {
        return std::unexpected(Error::not_found);
    }
    return loaded() ? bus_names_.find(name) + 1 : 1;
}

std::expected<void, Error> Mix::set_paused(std::uint32_t bus_id, bool paused) noexcept {
    if (!is_bus_id(bus_id)) {
        return std::unexpected(Error::invalid_argument);
    }
    (loaded() ? bus_names_[bus_id - 1].paused_or_active : master_paused_) = paused;
    pauses_changed_ = true;
    find_paused_buses();
    return {};
}

std::expected<void, Error> Mix::set_player_volume(std::uint32_t bus_id, float gain) noexcept {
    if (!is_bus_id(bus_id)) {
        return std::unexpected(Error::invalid_argument);
    }
    (loaded() ? bus_names_[bus_id - 1].player_volume : master_player_volume_) = gain;
    player_volumes_changed_ = true;
    return {};
}

std::expected<float, Error> Mix::player_volume_of_id(std::uint32_t bus_id) const noexcept {
    if (!is_bus_id(bus_id)) {
        return std::unexpected(Error::invalid_argument);
    }
    return loaded() ? bus_names_[bus_id - 1].player_volume : master_player_volume_;
}

std::expected<std::uint32_t, Error> Mix::find_snapshot(std::string_view name) const noexcept {
    const std::uint32_t number = snapshot_names_.find(name);
    if (number == MixNames::none || snapshot_names_[number].index == MixNames::none) {
        return std::unexpected(Error::not_found);
    }
    return number + 1;
}

std::expected<void, Error> Mix::set_snapshot_active(std::uint32_t snapshot_id,
                                                    bool active) noexcept {
    if (snapshot_id == 0 || snapshot_id > snapshot_names_.size()) {
        return std::unexpected(Error::invalid_argument);
    }
    MixNames::Name& name = snapshot_names_[snapshot_id - 1];
    name.paused_or_active = active;
    if (name.index != MixNames::none) {
        data_->snapshots().set_active(name.index, active);
    }
    return {};
}

void Mix::find_paused_buses() noexcept {
    const std::span<bool> paused(paused_buses_);
    paused[0] = wanted_pause(0);
    // Each parent comes before its children.
    for (std::uint32_t bus = 1; bus < bus_count(); ++bus) {
        paused[bus] = wanted_pause(bus) || paused[data_->parents()[bus]];
    }
}

std::span<const float> Mix::find_bus_gains() noexcept {
    const std::span<float> gains = std::span(bus_gains_).first(bus_count());
    compute_bus_gains(gains);
    return gains;
}

std::expected<std::uint32_t, Error> Mix::index_of_id(std::uint32_t bus_id) const noexcept {
    if (!is_bus_id(bus_id)) {
        return std::unexpected(Error::invalid_argument);
    }
    return loaded() ? bus_names_[bus_id - 1].index : 0;
}

std::expected<void, Error> Mix::find_buses_below(std::uint32_t bus_id,
                                                 std::span<bool> inside) const noexcept {
    const std::expected<std::uint32_t, Error> top = index_of_id(bus_id);
    if (!top) {
        return std::unexpected(top.error());
    }
    std::ranges::fill(inside, false);
    // Each parent comes before its children.
    for (std::uint32_t bus = 0; bus < bus_count(); ++bus) {
        inside[bus] = bus == *top || (bus > 0 && inside[data_->parents()[bus]]);
    }
    return {};
}

std::uint32_t Mix::bus_id(std::uint32_t bus) const noexcept {
    return loaded() ? data_->bus_numbers()[bus] + 1 : 1;
}

std::string_view Mix::bus_name(std::uint32_t bus) const noexcept {
    return loaded() ? bus_names_[data_->bus_numbers()[bus]].view() : data::master_bus_name;
}

void Mix::compute_bus_gains(std::span<float> gains) const noexcept {
    if (!loaded()) {
        gains[0] = master_player_volume_;
        return;
    }
    std::ranges::copy(data_->file_gains(), gains.begin());
    data_->snapshots().set_volumes(gains);
    data_->ducking().apply(gains);
    for (std::uint32_t bus = 0; bus < gains.size(); ++bus) {
        gains[bus] *= player_volume(bus);
    }
    // Each parent and each target of a send comes before the bus, and the
    // master bus is its own parent.
    for (std::uint32_t bus = 1; bus < gains.size(); ++bus) {
        float loudest = gains[data_->parents()[bus]];
        for (const BusSend& send : data_->sends(bus)) {
            float gain = send.gain * gains[send.target];
            for (std::uint32_t parent = data_->parents()[bus]; parent != send.joins;
                 parent = data_->parents()[parent]) {
                gain *= player_volume(parent);
            }
            loudest = std::max(loudest, gain);
        }
        gains[bus] *= loudest;
    }
}

void Mix::step_ducking(std::span<bool> playing, double seconds) noexcept {
    // Each child comes after its parent, so it has the sounds of all buses
    // below it when its turn comes.
    for (std::uint32_t bus = bus_count(); bus-- > 1;) {
        bool& parent = playing[data_->parents()[bus]];
        parent = parent || playing[bus];
    }
    data_->ducking().step(playing, seconds);
}

bool Mix::send_graph(CommandQueue& commands) noexcept {
    // The pauses that the new graph takes from the old one. The audio thread
    // owns its buses after the push.
    const std::span<const bool> old_paused(sent_paused_);
    std::array<bool, data::max_buses> new_pauses{};
    const std::span<bool> new_paused(new_pauses);
    for (std::uint32_t bus = 0; bus < data_->bus_count(); ++bus) {
        const std::uint32_t old =
            sent_ == nullptr ? bus : sent_->find_bus(data_->bus_numbers()[bus]);
        new_paused[bus] = old != BusState::no_bus && old_paused[old];
        data_->graph().start_player_volume(bus, player_volume(bus));
    }
    if (!commands.push(Command{
            .type = CommandType::set_bus_graph,
            .voice = 0,
            .start_number = 0,
            .start = VoiceStart(),
            .fade_frames = 0,
            .graph = &data_->graph(),
            .bus = 0,
            .paused = false,
        })) {
        return false;
    }
    sent_paused_ = new_pauses;
    const std::span<float> sent_volumes(sent_player_volumes_);
    for (std::uint32_t bus = 0; bus < data_->bus_count(); ++bus) {
        sent_volumes[bus] = player_volume(bus);
    }
    ++graphs_sent_;
    if (sent_ != nullptr) {
        sent_->retire(retired_, graphs_sent_);
        retired_ = sent_;
    }
    sent_ = data_;
    return true;
}

bool Mix::send_commands(CommandQueue& commands) noexcept {
    return (data_ == sent_ || send_graph(commands)) && send_pauses(commands) &&
           send_player_volumes(commands);
}

bool Mix::send_pauses(CommandQueue& commands) noexcept {
    if (!pauses_changed_) {
        return true;
    }
    const std::span<bool> sent(sent_paused_);
    for (std::uint32_t bus = 0; bus < bus_count(); ++bus) {
        const bool wanted = wanted_pause(bus);
        if (wanted == sent[bus]) {
            continue;
        }
        if (!commands.push(Command{
                .type = CommandType::set_bus_paused,
                .voice = 0,
                .start_number = 0,
                .start = VoiceStart(),
                .fade_frames = 0,
                .graph = nullptr,
                .bus = bus,
                .paused = wanted,
            })) {
            return false;
        }
        sent[bus] = wanted;
    }
    pauses_changed_ = false;
    return true;
}

bool Mix::send_player_volumes(CommandQueue& commands) noexcept {
    if (!player_volumes_changed_) {
        return true;
    }
    const std::span<float> sent(sent_player_volumes_);
    for (std::uint32_t bus = 0; bus < bus_count(); ++bus) {
        const float wanted = player_volume(bus);
        if (wanted == sent[bus]) {
            continue;
        }
        if (!commands.push(Command{
                .type = CommandType::set_bus_value,
                .voice = 0,
                .start_number = 0,
                .start = VoiceStart(),
                .fade_frames = player_volume_ramp_frames_,
                .graph = nullptr,
                .bus = bus,
                .paused = false,
                .ducking_gain = 1.0F,
                .value_kind = BusValue::player_volume,
                .value = static_cast<double>(wanted),
            })) {
            return false;
        }
        sent[bus] = wanted;
    }
    player_volumes_changed_ = false;
    return true;
}

void Mix::release_unused(std::uint32_t graphs_taken) noexcept {
    MixData** link = &retired_;
    while (*link != nullptr) {
        MixData* const old = *link;
        // The counts wrap at 2^32.
        if (static_cast<std::int32_t>(graphs_taken - old->free_after()) >= 0) {
            *link = old->next();
            MixData::destroy(old);
        } else {
            link = &old->next();
        }
    }
}

} // namespace rakit::audio
