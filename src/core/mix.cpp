#include "core/mix.hpp"

#include "core/bus_graph.hpp"
#include "core/bus_value.hpp"
#include "core/command_queue.hpp"
#include "core/decibels.hpp"
#include "core/diagnostics.hpp"
#include "core/ducking.hpp"
#include "core/effects.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/reverb.hpp"
#include "core/snapshots.hpp"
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
namespace {

// The value of a key of the mix file in the unit of the bus graph: a gain
// for a volume in dB.
double unit_value(BusValue kind, double value) noexcept {
    return kind == BusValue::volume ? static_cast<double>(gain_of_db(value)) : value;
}

// The value `kind` of `bus` in the mix file, as the base of the snapshots.
BlendedValue base_value(const data::BusDefinition& bus, std::uint32_t bus_index, BusValue kind,
                        double sample_rate) noexcept {
    double base = 0.0;
    // Where the fades start: at the base, or at a fully open filter.
    double start = 0.0;
    switch (kind) {
    case BusValue::volume:
        base = unit_value(kind, bus.volume_db);
        start = base;
        break;
    case BusValue::low_pass:
        base = bus.low_pass_hz;
        start = base > 0.0 ? base : max_cutoff_hz(sample_rate);
        break;
    case BusValue::high_pass:
        base = bus.high_pass_hz;
        start = base > 0.0 ? base : min_cutoff_hz;
        break;
    case BusValue::reverb_decay:
        base = bus.reverb.decay_seconds;
        start = base;
        break;
    case BusValue::reverb_damping:
        base = bus.reverb.damping;
        start = base;
        break;
    }
    BlendedValue value;
    value.bus = bus_index;
    value.kind = kind;
    value.base = base;
    value.fade_base = to_fade_scale(kind, start);
    value.value = base;
    value.sent_value = base;
    return value;
}

} // namespace

Mix::Mix(const HostAllocator& allocator, std::uint32_t sample_rate,
         std::uint32_t channel_count) noexcept
    : allocator_(allocator), sample_rate_(sample_rate), channel_count_(channel_count),
      ramp_frames_(std::max(std::uint32_t{1}, static_cast<std::uint32_t>(
                                                  std::lround(bus_ramp_seconds * sample_rate)))),
      names_(allocator, RKAU_MEMORY_TAG_MIX, NameOf{.names = &memory_.bus_names}),
      snapshot_names_(allocator, RKAU_MEMORY_TAG_MIX, NameOf{.names = &memory_.snapshot_names}) {}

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
        made = names_.reserve(memory.bus_count, 0).and_then([&] noexcept {
            return snapshot_names_.reserve(memory.snapshot_count, 0);
        });
    }
    if (!made) {
        names_.release();
        release(memory);
        return made;
    }
    memory_ = memory;
    bus_count_ = static_cast<std::uint32_t>(memory.bus_count);
    const std::span<std::uint16_t> parents(parents_);
    const std::span<float> file_gains(file_gains_);
    for (std::uint32_t bus = 0; bus < bus_count_; ++bus) {
        names_.insert(bus);
        // The master bus has no parent: it is its own here.
        const std::uint32_t parent = definition.buses[bus].parent;
        parents[bus] =
            static_cast<std::uint16_t>(parent == data::BusDefinition::no_bus ? 0 : parent);
        file_gains[bus] = gain_of_db(definition.buses[bus].volume_db);
    }
    find_paused_buses();
    graph_ = BusGraph(std::span(memory.buses, memory.bus_count),
                      std::span(memory.buffers, memory.buffer_size), memory.limiter, channel_count_,
                      ramp_frames_);
    ducking_ =
        Ducking(std::span(memory.rules, memory.rule_count),
                std::span(memory.ducked_buses, memory.ducked_count), sample_rate_, ramp_frames_);
    for (std::size_t index = 0; index < memory.snapshot_count; ++index) {
        snapshot_names_.insert(static_cast<std::uint32_t>(index));
    }
    snapshots_ = Snapshots(std::span(memory.snapshots, memory.snapshot_count),
                           std::span(memory.blended_values, memory.blended_count), sample_rate_,
                           ramp_frames_);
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
        state.high_pass =
            Filter(FilterKind::high_pass, bus.high_pass_hz, sample_rate_, ramp_frames_);
        state.low_pass = Filter(FilterKind::low_pass, bus.low_pass_hz, sample_rate_, ramp_frames_);
        state.volume = RampedGain(gain_of_db(bus.volume_db));
    }
    return make_sends(definition, memory)
        .and_then([&] noexcept { return make_reverbs(definition, memory); })
        .and_then([&] noexcept { return make_ducking(definition, memory); })
        .and_then([&] noexcept { return make_snapshots(definition, memory); })
        .and_then([&] noexcept { return make_names(buses, memory.bus_names); });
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

std::expected<void, Error> Mix::make_snapshots(const data::MixDefinition& definition,
                                               MixMemory& memory) const noexcept {
    const std::span<const data::SnapshotDefinition> snapshots = definition.snapshots.span();
    const std::span<const data::SnapshotValueDefinition> values = definition.snapshot_values.span();
    if (snapshots.empty()) {
        return {};
    }
    const std::expected<Snapshot*, Error> made =
        allocator_.create_array<Snapshot>(snapshots.size(), RKAU_MEMORY_TAG_MIX);
    if (!made) {
        return std::unexpected(made.error());
    }
    memory.snapshots = *made;
    memory.snapshot_count = snapshots.size();
    if (!values.empty()) {
        const std::expected<SnapshotValue*, Error> made_values =
            allocator_.create_array<SnapshotValue>(values.size(), RKAU_MEMORY_TAG_MIX);
        if (!made_values) {
            return std::unexpected(made_values.error());
        }
        memory.snapshot_values = *made_values;
        memory.snapshot_value_count = values.size();
        const std::expected<BlendedValue*, Error> blended =
            allocator_.create_array<BlendedValue>(values.size(), RKAU_MEMORY_TAG_MIX);
        if (!blended) {
            return std::unexpected(blended.error());
        }
        memory.blended_values = *blended;
    }
    for (std::size_t index = 0; index < values.size(); ++index) {
        const data::SnapshotValueDefinition& value = values[index];
        // The snapshots that set the same value share its place.
        std::uint32_t place = 0;
        while (place < memory.blended_count && (memory.blended_values[place].bus != value.bus ||
                                                memory.blended_values[place].kind != value.kind)) {
            ++place;
        }
        if (place == memory.blended_count) {
            memory.blended_values[place] =
                base_value(definition.buses[value.bus], value.bus, value.kind, sample_rate_);
            ++memory.blended_count;
        }
        memory.snapshot_values[index] = SnapshotValue{
            .place = place,
            .value = to_fade_scale(value.kind, unit_value(value.kind, value.value)),
        };
    }
    constexpr double milliseconds_per_second = 1000.0;
    for (std::size_t index = 0; index < snapshots.size(); ++index) {
        const data::SnapshotDefinition& snapshot = snapshots[index];
        memory.snapshots[index].values =
            std::span(memory.snapshot_values, memory.snapshot_value_count)
                .subspan(snapshot.first_value, snapshot.value_count);
        memory.snapshots[index].fade_seconds = snapshot.fade_ms / milliseconds_per_second;
    }
    return make_names(snapshots, memory.snapshot_names);
}

template <class Definition>
std::expected<void, Error> Mix::make_names(std::span<const Definition> definitions,
                                           NameList& names) const noexcept {
    std::size_t text_size = 0;
    for (const Definition& definition : definitions) {
        text_size += definition.name.size();
    }
    const std::expected<std::uint32_t*, Error> offsets =
        allocator_.allocate_array<std::uint32_t>(definitions.size() + 1, RKAU_MEMORY_TAG_MIX);
    if (!offsets) {
        return std::unexpected(offsets.error());
    }
    names.offsets = *offsets;
    names.count = definitions.size();
    // A text of 0 bytes needs no memory, but no name is empty.
    const std::expected<char*, Error> text =
        allocator_.allocate_array<char>(text_size, RKAU_MEMORY_TAG_MIX);
    if (!text) {
        return std::unexpected(text.error());
    }
    names.text = *text;
    names.text_size = text_size;
    std::uint32_t offset = 0;
    for (std::size_t index = 0; index < definitions.size(); ++index) {
        const std::string_view name = definitions[index].name;
        names.offsets[index] = offset;
        std::memcpy(names.text + offset, name.data(), name.size());
        offset += static_cast<std::uint32_t>(name.size());
    }
    names.offsets[definitions.size()] = offset;
    return {};
}

void Mix::release_names(const NameList& names) const noexcept {
    if (names.offsets != nullptr) {
        allocator_.deallocate_array(names.offsets, names.count + 1, RKAU_MEMORY_TAG_MIX);
    }
    if (names.text != nullptr) {
        allocator_.deallocate_array(names.text, names.text_size, RKAU_MEMORY_TAG_MIX);
    }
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
    if (memory.snapshots != nullptr) {
        allocator_.deallocate_array(memory.snapshots, memory.snapshot_count, RKAU_MEMORY_TAG_MIX);
    }
    if (memory.snapshot_values != nullptr) {
        allocator_.deallocate_array(memory.snapshot_values, memory.snapshot_value_count,
                                    RKAU_MEMORY_TAG_MIX);
    }
    if (memory.blended_values != nullptr) {
        allocator_.deallocate_array(memory.blended_values, memory.snapshot_value_count,
                                    RKAU_MEMORY_TAG_MIX);
    }
    release_names(memory.bus_names);
    release_names(memory.snapshot_names);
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

std::expected<std::uint32_t, Error> Mix::find_snapshot(std::string_view name) const noexcept {
    const std::uint32_t found = snapshot_names_.find(name);
    if (found == decltype(snapshot_names_)::not_found) {
        return std::unexpected(Error::not_found);
    }
    return found + 1;
}

std::expected<void, Error> Mix::set_snapshot_active(std::uint32_t snapshot_id,
                                                    bool active) noexcept {
    if (snapshot_id == 0 || snapshot_id > snapshots_.size()) {
        return std::unexpected(Error::invalid_argument);
    }
    snapshots_.set_active(snapshot_id - 1, active);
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

std::span<const float> Mix::find_bus_gains() noexcept {
    const std::span<float> gains = std::span(bus_gains_).first(bus_count_);
    std::copy_n(file_gains_.begin(), bus_count_, gains.begin());
    snapshots_.set_volumes(gains);
    ducking_.apply(gains);
    // Each parent and each target of a send comes before the bus, and the
    // master bus is its own parent.
    const std::span<const std::uint16_t> parents(parents_);
    for (std::uint32_t bus = 1; bus < bus_count_; ++bus) {
        float loudest = gains[parents[bus]];
        for (const BusSend& send : std::span(memory_.buses, memory_.bus_count)[bus].sends) {
            loudest = std::max(loudest, send.gain * gains[send.target]);
        }
        gains[bus] *= loudest;
    }
    return gains;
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
