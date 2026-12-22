#include "core/mix_data.hpp"

#include "core/bus_graph.hpp"
#include "core/bus_value.hpp"
#include "core/decibels.hpp"
#include "core/diagnostics.hpp"
#include "core/ducking.hpp"
#include "core/effects.hpp"
#include "core/error.hpp"
#include "core/filter_math.hpp"
#include "core/host_allocator.hpp"
#include "core/mix_names.hpp"
#include "core/plugins.hpp"
#include "core/reverb.hpp"
#include "core/snapshots.hpp"
#include "data/mix_reader.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace rakit::audio {
namespace {

constexpr double milliseconds_per_second = 1000.0;

// Makes `count` objects of T in `out`, which stays empty for 0.
template <class T>
std::expected<void, Error> make_array(const HostAllocator& allocator, std::size_t count,
                                      std::span<T>& out) noexcept {
    if (count == 0) {
        return {};
    }
    const std::expected<T*, Error> made = allocator.create_array<T>(count, RKAU_MEMORY_TAG_MIX);
    if (!made) {
        return std::unexpected(made.error());
    }
    out = std::span(*made, count);
    return {};
}

template <class T> void release_array(const HostAllocator& allocator, std::span<T> items) noexcept {
    if (!items.empty()) {
        allocator.deallocate_array(items.data(), items.size(), RKAU_MEMORY_TAG_MIX);
    }
}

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
    case BusValue::player_volume:
        // The game sets it: no mix file or snapshot has one.
        base = 1.0;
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

// The value of now of the bus `bus`: the one of the snapshots, or
// `file_value` when no snapshot sets it.
double value_of(std::span<const BlendedValue> values, std::uint32_t bus, BusValue kind,
                double file_value) noexcept {
    const auto found = std::ranges::find_if(values, [&](const BlendedValue& value) noexcept {
        return value.bus == bus && value.kind == kind;
    });
    return found == values.end() ? file_value : found->value;
}

// True for settings that need no new reverb: only its levels can differ.
bool same_room(const ReverbSettings& first, const ReverbSettings& second) noexcept {
    return first.room_size == second.room_size && first.pre_delay_ms == second.pre_delay_ms;
}

} // namespace

std::expected<MixData*, Error> MixData::create(const HostAllocator& allocator,
                                               const MixFormat& format,
                                               const Source& source) noexcept {
    const std::expected<MixData*, Error> mix =
        allocator.create<MixData>(RKAU_MEMORY_TAG_MIX, allocator);
    if (!mix) {
        return mix;
    }
    if (const std::expected<void, Error> made = (*mix)->make(format, source); !made) {
        destroy(*mix);
        return std::unexpected(made.error());
    }
    return mix;
}

void MixData::destroy(MixData* mix) noexcept {
    mix->allocator_.destroy(mix, RKAU_MEMORY_TAG_MIX);
}

MixData::~MixData() {
    for (SharedEffect* shared : shared_effects_) {
        if (shared == nullptr) {
            continue;
        }
        --shared->users;
        if (shared->users == 0) {
            shared->type->destroy(shared->effect);
            allocator_.destroy(shared, RKAU_MEMORY_TAG_MIX);
        }
    }
    release_array(allocator_, shared_effects_);
    release_array(allocator_, effects_);
    release_array(allocator_, effect_settings_);
    for (SharedReverb* reverb : reverbs_) {
        if (reverb == nullptr) {
            continue;
        }
        --reverb->users;
        if (reverb->users == 0) {
            release_array(allocator_, reverb->samples);
            allocator_.destroy(reverb, RKAU_MEMORY_TAG_MIX);
        }
    }
    release_array(allocator_, buses_);
    release_array(allocator_, buffers_);
    if (limiter_ != nullptr) {
        allocator_.destroy(limiter_, RKAU_MEMORY_TAG_MIX);
    }
    release_array(allocator_, sends_);
    release_array(allocator_, rules_);
    release_array(allocator_, ducked_memory_);
    release_array(allocator_, snapshots_memory_);
    release_array(allocator_, snapshot_values_);
    release_array(allocator_, blended_memory_);
}

std::expected<void, Error> MixData::make(const MixFormat& format, const Source& source) noexcept {
    const data::MixDefinition& definition = *source.definition;
    const std::span<const data::BusDefinition> buses = definition.buses.span();
    const std::span<std::uint32_t> numbers(bus_numbers_);
    const std::span<std::uint16_t> parents(parents_);
    const std::span<float> gains(file_gains_);
    for (std::size_t bus = 0; bus < buses.size(); ++bus) {
        numbers[bus] = source.bus_names->find(buses[bus].name);
        parents[bus] = static_cast<std::uint16_t>(
            buses[bus].parent == data::BusDefinition::no_bus ? 0 : buses[bus].parent);
        gains[bus] = gain_of_db(buses[bus].volume_db);
    }
    const std::span<const data::SnapshotDefinition> new_snapshots = definition.snapshots.span();
    const std::span<std::uint32_t> snapshot_numbers(snapshot_numbers_);
    for (std::size_t index = 0; index < new_snapshots.size(); ++index) {
        snapshot_numbers[index] = source.snapshot_names->find(new_snapshots[index].name);
    }
    if (definition.has_limiter) {
        const std::expected<Limiter*, Error> made = allocator_.create<Limiter>(
            RKAU_MEMORY_TAG_MIX, definition.limiter, format.sample_rate, format.channel_count);
        if (!made) {
            return std::unexpected(made.error());
        }
        limiter_ = *made;
    }
    // The ducking and the snapshots come first: the buses start with their
    // values of now.
    const std::expected<void, Error> made =
        make_array(allocator_, buses.size(), buses_)
            .and_then([&] noexcept { return make_ducking(source, format); })
            .and_then([&] noexcept { return make_snapshots(source, format); })
            .and_then([&] noexcept {
                make_buses(source, format);
                return make_sends(source);
            })
            .and_then([&] noexcept { return make_reverbs(source, format); })
            .and_then([&] noexcept { return make_effects(source, format); });
    if (!made) {
        return made;
    }
    const std::size_t buffer_size =
        (buses.size() - 1) * block_frames * std::size_t{format.channel_count};
    if (const std::expected<void, Error> buffers = make_array(allocator_, buffer_size, buffers_);
        !buffers) {
        return buffers;
    }
    bool fades = false;
    if (source.sent != nullptr) {
        map_buses(*source.sent, moved_buses_);
        for (std::uint32_t bus = 0; bus < bus_count(); ++bus) {
            buses_[bus].previous = source.sent->find_bus(bus_numbers()[bus]);
        }
        fades = changes_way(*source.sent);
    }
    graph_ = BusGraph(buses_, buffers_, limiter_, format.channel_count, format.ramp_frames);
    graph_.set_replacement(moved_buses_, fades);
    return {};
}

std::expected<void, Error> MixData::make_ducking(const Source& source,
                                                 const MixFormat& format) noexcept {
    const std::span<const data::DuckingDefinition> rules = source.definition->ducking.span();
    if (const std::expected<void, Error> made =
            make_array(allocator_, rules.size(), rules_).and_then([&] noexcept {
                return make_array(allocator_, rules.size(), ducked_memory_);
            });
        !made) {
        return made;
    }
    std::uint32_t ducked_count = 0;
    for (std::size_t index = 0; index < rules.size(); ++index) {
        const data::DuckingDefinition& rule = rules[index];
        // The rules with the same target share its place.
        std::uint32_t place = 0;
        while (place < ducked_count && ducked_memory_[place].bus != rule.target) {
            ++place;
        }
        if (place == ducked_count) {
            ducked_memory_[place].bus = rule.target;
            ++ducked_count;
        }
        // The rule between the same two buses goes on. With more than one, they
        // go on in their order.
        const auto earlier =
            std::ranges::count_if(rules.first(index), [&](const auto& other) noexcept {
                return other.when == rule.when && other.target == rule.target;
            });
        rules_[index] = DuckingRule{
            .when = rule.when,
            .ducked = place,
            .amount_db = rule.amount_db,
            .attack_seconds = rule.attack_ms / milliseconds_per_second,
            .release_seconds = rule.release_ms / milliseconds_per_second,
            .level = source.last == nullptr
                         ? 0.0
                         : source.last->ducking_level(bus_numbers()[rule.when],
                                                      bus_numbers()[rule.target], earlier),
        };
    }
    ducking_ =
        Ducking(rules_, ducked_memory_.first(ducked_count), format.sample_rate, format.ramp_frames);
    ducking_.start_from_levels();
    return {};
}

std::expected<void, Error> MixData::make_snapshots(const Source& source,
                                                   const MixFormat& format) noexcept {
    const data::MixDefinition& definition = *source.definition;
    const std::span<const data::SnapshotDefinition> new_snapshots = definition.snapshots.span();
    const std::span<const data::SnapshotValueDefinition> values = definition.snapshot_values.span();
    if (const std::expected<void, Error> made =
            make_array(allocator_, new_snapshots.size(), snapshots_memory_)
                .and_then([&] noexcept {
                    return make_array(allocator_, values.size(), snapshot_values_);
                })
                .and_then([&] noexcept {
                    return make_array(allocator_, values.size(), blended_memory_);
                });
        !made) {
        return made;
    }
    for (std::size_t index = 0; index < values.size(); ++index) {
        const data::SnapshotValueDefinition& value = values[index];
        // The snapshots that set the same value share its place.
        std::uint32_t place = 0;
        while (place < blended_count_ && (blended_memory_[place].bus != value.bus ||
                                          blended_memory_[place].kind != value.kind)) {
            ++place;
        }
        if (place == blended_count_) {
            blended_memory_[place] =
                base_value(definition.buses[value.bus], value.bus, value.kind, format.sample_rate);
            ++blended_count_;
        }
        snapshot_values_[index] = SnapshotValue{
            .place = place,
            .value = to_fade_scale(value.kind, unit_value(value.kind, value.value)),
        };
    }
    for (std::size_t index = 0; index < new_snapshots.size(); ++index) {
        const data::SnapshotDefinition& definition_of = new_snapshots[index];
        Snapshot& snapshot = snapshots_memory_[index];
        snapshot.values = std::span<const SnapshotValue>(snapshot_values_)
                              .subspan(definition_of.first_value, definition_of.value_count);
        snapshot.fade_seconds = definition_of.fade_ms / milliseconds_per_second;
        const std::uint32_t number = std::span(snapshot_numbers_)[index];
        snapshot.active = (*source.snapshot_names)[number].paused_or_active;
        if (source.last != nullptr) {
            const std::span<const std::uint32_t> old = source.last->snapshot_numbers();
            const auto found = std::ranges::find(old, number);
            if (found != old.end()) {
                snapshot.amount =
                    source.last->snapshots_memory_[static_cast<std::size_t>(found - old.begin())]
                        .amount;
            }
        }
    }
    snapshots_ = Snapshots(snapshots_memory_, blended_memory_.first(blended_count_),
                           format.sample_rate, format.ramp_frames);
    snapshots_.start_from_amounts();
    return {};
}

void MixData::make_buses(const Source& source, const MixFormat& format) noexcept {
    const std::span<const data::BusDefinition> buses = source.definition->buses.span();
    const std::span<const BlendedValue> blended = blended_memory_.first(blended_count_);
    for (std::uint32_t index = 0; index < buses.size(); ++index) {
        const data::BusDefinition& bus = buses[index];
        const auto value = [&](BusValue kind, double file_value) noexcept {
            return value_of(blended, index, kind, file_value);
        };
        BusState& state = buses_[index];
        state.parent = bus.parent == data::BusDefinition::no_bus ? BusState::no_bus : bus.parent;
        state.high_pass =
            Filter(FilterKind::high_pass, value(BusValue::high_pass, bus.high_pass_hz),
                   format.sample_rate, format.ramp_frames);
        state.low_pass = Filter(FilterKind::low_pass, value(BusValue::low_pass, bus.low_pass_hz),
                                format.sample_rate, format.ramp_frames);
        state.volume = RampedGain(static_cast<float>(
            value(BusValue::volume, unit_value(BusValue::volume, bus.volume_db))));
        state.ducking = RampedGain(ducking_.gain_of(index));
        state.reverb_decay_seconds = value(BusValue::reverb_decay, bus.reverb.decay_seconds);
        state.reverb_damping = value(BusValue::reverb_damping, bus.reverb.damping);
    }
}

std::expected<void, Error> MixData::make_sends(const Source& source) noexcept {
    const std::span<const data::SendDefinition> sends = source.definition->sends.span();
    if (const std::expected<void, Error> made = make_array(allocator_, sends.size(), sends_);
        !made) {
        return made;
    }
    for (std::size_t index = 0; index < sends.size(); ++index) {
        const float gain = gain_of_db(sends[index].level_db);
        sends_[index] =
            BusSend{.target = sends[index].target, .gain = gain, .level = RampedGain(gain)};
    }
    for (std::size_t index = 0; index < buses_.size(); ++index) {
        const data::BusDefinition& bus = source.definition->buses[index];
        buses_[index].sends = sends_.subspan(bus.first_send, bus.send_count);
        for (BusSend& send : buses_[index].sends) {
            send.joins = find_join(static_cast<std::uint32_t>(index), send.target);
        }
    }
    return {};
}

std::uint32_t MixData::find_join(std::uint32_t bus, std::uint32_t target) const noexcept {
    // Each parent has a lower index than its children.
    while (bus != target) {
        std::uint32_t& lower = bus > target ? bus : target;
        lower = parents()[lower];
    }
    return bus;
}

std::expected<void, Error> MixData::make_reverbs(const Source& source,
                                                 const MixFormat& format) noexcept {
    const std::span<const data::BusDefinition> buses = source.definition->buses.span();
    const std::span<SharedReverb*> reverbs(reverbs_);
    for (std::size_t index = 0; index < buses.size(); ++index) {
        if (!buses[index].has_reverb) {
            continue;
        }
        BusState& state = buses_[index];
        const std::uint32_t old = source.sent == nullptr
                                      ? BusState::no_bus
                                      : source.sent->find_bus(std::span(bus_numbers_)[index]);
        SharedReverb* reverb =
            old == BusState::no_bus ? nullptr : std::span(source.sent->reverbs_)[old];
        if (reverb != nullptr && same_room(reverb->settings, buses[index].reverb)) {
            ++reverb->users;
        } else {
            ReverbSettings settings = buses[index].reverb;
            settings.decay_seconds = state.reverb_decay_seconds;
            settings.damping = state.reverb_damping;
            const std::expected<SharedReverb*, Error> made = make_reverb(settings, format);
            if (!made) {
                return std::unexpected(made.error());
            }
            reverb = *made;
            if (source.sent != nullptr) {
                reverb->reverb.fade_in(format.ramp_frames);
            }
        }
        reverbs[index] = reverb;
        state.reverb = &reverb->reverb;
    }
    return {};
}

std::expected<SharedReverb*, Error> MixData::make_reverb(const ReverbSettings& settings,
                                                         const MixFormat& format) const noexcept {
    const std::size_t size = Reverb::memory_size(format.sample_rate);
    const std::expected<float*, Error> samples =
        allocator_.allocate_array<float>(size, RKAU_MEMORY_TAG_MIX);
    if (!samples) {
        return std::unexpected(samples.error());
    }
    const std::span<float> memory(*samples, size);
    const std::expected<SharedReverb*, Error> reverb = allocator_.create<SharedReverb>(
        RKAU_MEMORY_TAG_MIX, Reverb(settings, format.sample_rate, format.channel_count, memory),
        memory, settings);
    if (!reverb) {
        release_array(allocator_, memory);
    }
    return reverb;
}

std::expected<void, Error> MixData::make_effects(const Source& source,
                                                 const MixFormat& format) noexcept {
    const std::size_t count = source.definition->effects.size();
    if (const std::expected<void, Error> made =
            make_array(allocator_, count, shared_effects_)
                .and_then([&] noexcept { return make_array(allocator_, count, effects_); })
                .and_then([&] noexcept {
                    return make_array(allocator_, count * max_effect_settings, effect_settings_);
                });
        !made) {
        return made;
    }
    const std::span<const data::BusDefinition> buses = source.definition->buses.span();
    for (std::uint32_t bus = 0; bus < buses.size(); ++bus) {
        for (std::uint32_t place = 0; place < buses[bus].effect_count; ++place) {
            if (const std::expected<void, Error> made =
                    make_effect(source, format, bus, place, buses[bus].first_effect + place);
                !made) {
                return made;
            }
        }
        buses_[bus].effects = effects_.subspan(buses[bus].first_effect, buses[bus].effect_count);
    }
    return {};
}

std::expected<void, Error> MixData::make_effect(const Source& source, const MixFormat& format,
                                                std::uint32_t bus, std::uint32_t place,
                                                std::size_t index) noexcept {
    const data::EffectDefinition& definition = source.definition->effects[index];
    EffectType* const type = source.effect_types[definition.type];
    const std::size_t setting_count = type->settings().size();
    const std::span<float> settings =
        effect_settings_.subspan(index * max_effect_settings, max_effect_settings);
    std::ranges::copy(definition.settings, settings.begin());
    BusEffect& effect = effects_[index];
    effect.type = type;
    effect.settings = settings.data();
    // The effect at the same place of the same bus in the graph that this one
    // replaces goes on, when it has the same type and can take the settings.
    const std::uint32_t old =
        source.sent == nullptr ? BusState::no_bus : source.sent->find_bus(bus_numbers()[bus]);
    if (old != BusState::no_bus && place < source.sent->buses_[old].effects.size()) {
        const BusEffect& old_effect = source.sent->buses_[old].effects[place];
        const auto old_index = static_cast<std::size_t>(&old_effect - source.sent->effects_.data());
        SharedEffect* shared = source.sent->shared_effects_[old_index];
        const bool same_settings = std::ranges::equal(
            settings.first(setting_count), std::span(old_effect.settings, setting_count));
        if (old_effect.type == type && (same_settings || type->can_set_settings())) {
            ++shared->users;
            shared_effects_[index] = shared;
            effect.effect = shared->effect;
            effect.new_settings = !same_settings;
            return {};
        }
    }
    const std::expected<void*, Error> created = type->create(
        static_cast<std::uint32_t>(format.sample_rate), format.channel_count, settings.data());
    if (!created) {
        source.sink->report(Severity::error, definition.position,
                            MessageBuilder()
                                .append("the effect plug-in '")
                                .append(type->name())
                                .append("' could not make the effect")
                                .view());
        return std::unexpected(created.error());
    }
    void* made = *created;
    const std::expected<SharedEffect*, Error> shared =
        allocator_.create<SharedEffect>(RKAU_MEMORY_TAG_MIX, type, made);
    if (!shared) {
        type->destroy(made);
        return std::unexpected(shared.error());
    }
    shared_effects_[index] = *shared;
    effect.effect = made;
    return {};
}

std::uint32_t MixData::find_bus(std::uint32_t number) const noexcept {
    const std::span<const std::uint32_t> numbers = bus_numbers();
    const auto found = std::ranges::find(numbers, number);
    return found == numbers.end() ? BusState::no_bus
                                  : static_cast<std::uint32_t>(found - numbers.begin());
}

void MixData::map_buses(const MixData& old, std::span<std::uint16_t> moved_buses) const noexcept {
    for (std::uint32_t bus = 0; bus < old.bus_count(); ++bus) {
        const std::uint32_t moved = find_bus(old.bus_numbers()[bus]);
        moved_buses[bus] = static_cast<std::uint16_t>(moved == BusState::no_bus ? 0 : moved);
    }
}

bool MixData::changes_way(const MixData& sent) const noexcept {
    if ((limiter_ == nullptr) != (sent.limiter_ == nullptr)) {
        return true;
    }
    for (std::uint32_t old = 0; old < sent.bus_count(); ++old) {
        if (changes_way(sent, old)) {
            return true;
        }
    }
    return false;
}

double MixData::ducking_level(std::uint32_t when, std::uint32_t target,
                              std::ptrdiff_t earlier) const noexcept {
    for (const DuckingRule& rule : rules_) {
        if (bus_numbers()[rule.when] != when ||
            bus_numbers()[ducked_memory_[rule.ducked].bus] != target) {
            continue;
        }
        if (earlier == 0) {
            return rule.level;
        }
        --earlier;
    }
    return 0.0;
}

bool MixData::changes_way(const MixData& sent, std::uint32_t sent_bus) const noexcept {
    const std::uint32_t bus = find_bus(sent.bus_numbers()[sent_bus]);
    if (bus == BusState::no_bus) {
        return true;
    }
    const std::span<const BusEffect> effects = buses_[bus].effects;
    const std::span<const BusEffect> sent_effects = sent.buses_[sent_bus].effects;
    if (!std::ranges::equal(effects, sent_effects,
                            [](const BusEffect& first, const BusEffect& second) noexcept {
                                return first.effect == second.effect;
                            })) {
        return true;
    }
    if (std::span(reverbs_)[bus] != std::span(sent.reverbs_)[sent_bus] ||
        bus_numbers()[parents()[bus]] != sent.bus_numbers()[sent.parents()[sent_bus]]) {
        return true;
    }
    return std::ranges::any_of(sent.sends(sent_bus), [&](const BusSend& old) noexcept {
        return std::ranges::none_of(sends(bus), [&](const BusSend& send) noexcept {
            return bus_numbers()[send.target] == sent.bus_numbers()[old.target];
        });
    });
}

} // namespace rakit::audio
