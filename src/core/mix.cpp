#include "core/mix.hpp"

#include "core/bus_graph.hpp"
#include "core/command_queue.hpp"
#include "core/decibels.hpp"
#include "core/diagnostics.hpp"
#include "core/ducking.hpp"
#include "core/effects.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/reverb.hpp"
#include "data/mix_reader.hpp"
#include "data/toml.hpp"
#include "data/toml_file.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

Mix::Mix(const HostAllocator& allocator, std::uint32_t sample_rate,
         std::uint32_t channel_count) noexcept
    : allocator_(allocator), sample_rate_(sample_rate), channel_count_(channel_count),
      ramp_frames_(std::max(std::uint32_t{1}, static_cast<std::uint32_t>(
                                                  std::lround(bus_ramp_seconds * sample_rate)))),
      names_(allocator, RKAU_MEMORY_TAG_MIX, BusName{.memory = &memory_}) {}

Mix::~Mix() {
    release(memory_);
}

std::expected<void, Error> Mix::load(std::string_view path, const rkau_file_interface& files,
                                     const DiagnosticSink& sink) noexcept {
    if (loaded_ || files.load == nullptr) {
        return std::unexpected(Error::invalid_argument);
    }
    const std::expected<data::TomlDocument, Error> document =
        data::load_toml_file(path, files, allocator_, sink);
    if (!document) {
        return std::unexpected(document.error());
    }
    data::MixDefinition definition(allocator_, RKAU_MEMORY_TAG_TEMPORARY);
    if (const std::expected<void, Error> read =
            data::read_mix_file(document->root(), sample_rate_, sink, definition);
        !read) {
        return read;
    }
    MixMemory memory;
    std::expected<void, Error> made = make(definition, memory);
    if (made) {
        made = names_.reserve(memory.bus_count, 0);
    }
    if (!made) {
        release(memory);
        return made;
    }
    memory_ = memory;
    bus_count_ = static_cast<std::uint32_t>(memory.bus_count);
    const std::span<std::uint16_t> parents(parents_);
    for (std::uint32_t bus = 0; bus < bus_count_; ++bus) {
        names_.insert(bus);
        // The master bus has no parent: it is its own here.
        const std::uint32_t parent = definition.buses[bus].parent;
        parents[bus] =
            static_cast<std::uint16_t>(parent == data::BusDefinition::no_bus ? 0 : parent);
    }
    find_paused_buses();
    graph_ = BusGraph(std::span(memory.buses, memory.bus_count),
                      std::span(memory.buffers, memory.buffer_size), memory.limiter, channel_count_,
                      ramp_frames_);
    ducking_ =
        Ducking(std::span(memory.rules, memory.rule_count),
                std::span(memory.ducked_buses, memory.ducked_count), sample_rate_, ramp_frames_);
    loaded_ = true;
    graph_waits_ = true;
    return {};
}

std::expected<void, Error> Mix::make(const data::MixDefinition& definition,
                                     MixMemory& memory) const noexcept {
    const std::span<const data::BusDefinition> buses = definition.buses.span();
    const std::expected<BusState*, Error> states =
        allocator_.create_array<BusState>(buses.size(), RKAU_MEMORY_TAG_MIX);
    if (!states) {
        return std::unexpected(states.error());
    }
    memory.buses = *states;
    memory.bus_count = buses.size();
    if (buses.size() > 1) {
        const std::size_t size = (buses.size() - 1) * block_frames * channel_count_;
        const std::expected<float*, Error> buffers =
            allocator_.allocate_array<float>(size, RKAU_MEMORY_TAG_MIX);
        if (!buffers) {
            return std::unexpected(buffers.error());
        }
        memory.buffers = *buffers;
        memory.buffer_size = size;
    }
    if (definition.has_limiter) {
        const std::expected<Limiter*, Error> limiter = allocator_.create<Limiter>(
            RKAU_MEMORY_TAG_MIX, definition.limiter, sample_rate_, channel_count_);
        if (!limiter) {
            return std::unexpected(limiter.error());
        }
        memory.limiter = *limiter;
    }
    for (std::size_t index = 0; index < buses.size(); ++index) {
        const data::BusDefinition& bus = buses[index];
        BusState& state = memory.buses[index];
        state.parent = bus.parent == data::BusDefinition::no_bus ? BusState::no_parent : bus.parent;
        if (bus.high_pass_hz > 0.0) {
            state.high_pass = Filter(FilterKind::high_pass, bus.high_pass_hz, sample_rate_);
        }
        if (bus.low_pass_hz > 0.0) {
            state.low_pass = Filter(FilterKind::low_pass, bus.low_pass_hz, sample_rate_);
        }
        state.volume = RampedGain(gain_of_db(bus.volume_db));
    }
    return make_sends(definition, memory)
        .and_then([&] noexcept { return make_reverbs(definition, memory); })
        .and_then([&] noexcept { return make_ducking(definition, memory); })
        .and_then([&] noexcept { return make_names(definition, memory); });
}

std::expected<void, Error> Mix::make_sends(const data::MixDefinition& definition,
                                           MixMemory& memory) const noexcept {
    const std::span<const data::SendDefinition> sends = definition.sends.span();
    if (sends.empty()) {
        return {};
    }
    const std::expected<BusSend*, Error> made =
        allocator_.create_array<BusSend>(sends.size(), RKAU_MEMORY_TAG_MIX);
    if (!made) {
        return std::unexpected(made.error());
    }
    memory.sends = *made;
    memory.send_count = sends.size();
    for (std::size_t index = 0; index < sends.size(); ++index) {
        memory.sends[index] =
            BusSend{.target = sends[index].target, .gain = gain_of_db(sends[index].level_db)};
    }
    for (std::size_t index = 0; index < memory.bus_count; ++index) {
        const data::BusDefinition& bus = definition.buses[index];
        memory.buses[index].sends = std::span(memory.sends + bus.first_send, bus.send_count);
    }
    return {};
}

std::expected<void, Error> Mix::make_reverbs(const data::MixDefinition& definition,
                                             MixMemory& memory) const noexcept {
    const std::span<const data::BusDefinition> buses = definition.buses.span();
    const auto count = static_cast<std::size_t>(
        std::ranges::count_if(buses, [](const auto& bus) noexcept { return bus.has_reverb; }));
    if (count == 0) {
        return {};
    }
    const std::size_t size = Reverb::memory_size(sample_rate_);
    const std::expected<float*, Error> samples =
        allocator_.allocate_array<float>(count * size, RKAU_MEMORY_TAG_MIX);
    if (!samples) {
        return std::unexpected(samples.error());
    }
    memory.reverb_samples = *samples;
    memory.reverb_size = count * size;
    float* next = memory.reverb_samples;
    for (std::size_t index = 0; index < buses.size(); ++index) {
        if (!buses[index].has_reverb) {
            continue;
        }
        const std::expected<Reverb*, Error> reverb =
            allocator_.create<Reverb>(RKAU_MEMORY_TAG_MIX, buses[index].reverb, sample_rate_,
                                      channel_count_, std::span(next, size));
        if (!reverb) {
            return std::unexpected(reverb.error());
        }
        memory.buses[index].reverb = *reverb;
        next += size;
    }
    return {};
}

std::expected<void, Error> Mix::make_ducking(const data::MixDefinition& definition,
                                             MixMemory& memory) const noexcept {
    const std::span<const data::DuckingDefinition> rules = definition.ducking.span();
    if (rules.empty()) {
        return {};
    }
    const std::expected<DuckingRule*, Error> made =
        allocator_.create_array<DuckingRule>(rules.size(), RKAU_MEMORY_TAG_MIX);
    if (!made) {
        return std::unexpected(made.error());
    }
    memory.rules = *made;
    memory.rule_count = rules.size();
    const std::expected<DuckedBus*, Error> ducked =
        allocator_.create_array<DuckedBus>(rules.size(), RKAU_MEMORY_TAG_MIX);
    if (!ducked) {
        return std::unexpected(ducked.error());
    }
    memory.ducked_buses = *ducked;
    constexpr double milliseconds_per_second = 1000.0;
    for (std::size_t index = 0; index < rules.size(); ++index) {
        const data::DuckingDefinition& rule = rules[index];
        // The rules with the same target share its place.
        std::uint32_t place = 0;
        while (place < memory.ducked_count && memory.ducked_buses[place].bus != rule.target) {
            ++place;
        }
        if (place == memory.ducked_count) {
            memory.ducked_buses[place].bus = rule.target;
            ++memory.ducked_count;
        }
        memory.rules[index] = DuckingRule{
            .when = rule.when,
            .ducked = place,
            .amount_db = rule.amount_db,
            .attack_seconds = rule.attack_ms / milliseconds_per_second,
            .release_seconds = rule.release_ms / milliseconds_per_second,
            .level = 0.0,
        };
    }
    return {};
}

std::expected<void, Error> Mix::make_names(const data::MixDefinition& definition,
                                           MixMemory& memory) const noexcept {
    const std::span<const data::BusDefinition> buses = definition.buses.span();
    std::size_t names_size = 0;
    for (const data::BusDefinition& bus : buses) {
        names_size += bus.name.size();
    }
    const std::expected<std::uint32_t*, Error> offsets =
        allocator_.allocate_array<std::uint32_t>(buses.size() + 1, RKAU_MEMORY_TAG_MIX);
    if (!offsets) {
        return std::unexpected(offsets.error());
    }
    memory.name_offsets = *offsets;
    // A name list of 0 bytes needs no memory, but no bus has an empty name.
    const std::expected<char*, Error> names =
        allocator_.allocate_array<char>(names_size, RKAU_MEMORY_TAG_MIX);
    if (!names) {
        return std::unexpected(names.error());
    }
    memory.names = *names;
    memory.names_size = names_size;
    std::uint32_t offset = 0;
    for (std::size_t index = 0; index < buses.size(); ++index) {
        const std::string_view name = buses[index].name;
        memory.name_offsets[index] = offset;
        std::memcpy(memory.names + offset, name.data(), name.size());
        offset += static_cast<std::uint32_t>(name.size());
    }
    memory.name_offsets[buses.size()] = offset;
    return {};
}

void Mix::release(MixMemory& memory) const noexcept {
    if (memory.buses != nullptr) {
        for (const BusState& bus : std::span(memory.buses, memory.bus_count)) {
            if (bus.reverb != nullptr) {
                allocator_.destroy(bus.reverb, RKAU_MEMORY_TAG_MIX);
            }
        }
        allocator_.deallocate_array(memory.buses, memory.bus_count, RKAU_MEMORY_TAG_MIX);
    }
    if (memory.buffers != nullptr) {
        allocator_.deallocate_array(memory.buffers, memory.buffer_size, RKAU_MEMORY_TAG_MIX);
    }
    if (memory.limiter != nullptr) {
        allocator_.destroy(memory.limiter, RKAU_MEMORY_TAG_MIX);
    }
    if (memory.sends != nullptr) {
        allocator_.deallocate_array(memory.sends, memory.send_count, RKAU_MEMORY_TAG_MIX);
    }
    if (memory.reverb_samples != nullptr) {
        allocator_.deallocate_array(memory.reverb_samples, memory.reverb_size, RKAU_MEMORY_TAG_MIX);
    }
    if (memory.rules != nullptr) {
        allocator_.deallocate_array(memory.rules, memory.rule_count, RKAU_MEMORY_TAG_MIX);
    }
    if (memory.ducked_buses != nullptr) {
        allocator_.deallocate_array(memory.ducked_buses, memory.rule_count, RKAU_MEMORY_TAG_MIX);
    }
    if (memory.name_offsets != nullptr) {
        allocator_.deallocate_array(memory.name_offsets, memory.bus_count + 1, RKAU_MEMORY_TAG_MIX);
    }
    if (memory.names != nullptr) {
        allocator_.deallocate_array(memory.names, memory.names_size, RKAU_MEMORY_TAG_MIX);
    }
    memory = MixMemory{};
}

std::uint32_t Mix::bus_index(std::string_view name) const noexcept {
    if (!loaded_) {
        return name == data::master_bus_name ? 0 : no_bus;
    }
    const std::uint32_t found = names_.find(name);
    return found == decltype(names_)::not_found ? no_bus : found;
}

std::expected<std::uint32_t, Error> Mix::find(std::string_view name) const noexcept {
    const std::uint32_t index = bus_index(name);
    if (index == no_bus) {
        return std::unexpected(Error::not_found);
    }
    return index + 1;
}

std::expected<void, Error> Mix::set_paused(std::uint32_t bus_id, bool paused) noexcept {
    if (bus_id == 0 || bus_id > bus_count_) {
        return std::unexpected(Error::invalid_argument);
    }
    const std::span<bool> wanted(wanted_paused_);
    wanted[bus_id - 1] = paused;
    pauses_changed_ = true;
    find_paused_buses();
    return {};
}

void Mix::find_paused_buses() noexcept {
    const std::span<const bool> wanted(wanted_paused_);
    const std::span<const std::uint16_t> parents(parents_);
    const std::span<bool> paused(paused_buses_);
    // Each parent comes before its children.
    for (std::uint32_t bus = 0; bus < bus_count_; ++bus) {
        paused[bus] = wanted[bus] || (bus != 0 && paused[parents[bus]]);
    }
}

void Mix::step_ducking(std::span<bool> playing, double seconds) noexcept {
    const std::span<const std::uint16_t> parents(parents_);
    // Each child comes after its parent, so it has the sounds of all buses
    // below it when its turn comes. The master bus is its own parent.
    for (std::uint32_t bus = bus_count_; bus-- > 1;) {
        playing[parents[bus]] = playing[parents[bus]] || playing[bus];
    }
    ducking_.step(playing, seconds);
}

bool Mix::send_commands(CommandQueue& commands) noexcept {
    if (graph_waits_) {
        if (!commands.push(Command{
                .type = CommandType::set_bus_graph,
                .voice = 0,
                .start_number = 0,
                .start = VoiceStart(),
                .fade_frames = 0,
                .graph = &graph_,
                .bus = 0,
                .paused = false,
            })) {
            return false;
        }
        graph_waits_ = false;
    }
    if (pauses_changed_) {
        const std::span<const bool> wanted(wanted_paused_.data(), bus_count_);
        const std::span<bool> sent(sent_paused_.data(), bus_count_);
        for (std::uint32_t bus = 0; bus < bus_count_; ++bus) {
            if (wanted[bus] == sent[bus]) {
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
                    .paused = wanted[bus],
                })) {
                return false;
            }
            sent[bus] = wanted[bus];
        }
        pauses_changed_ = false;
    }
    return true;
}

} // namespace rakit::audio
