// What one load of the mix file makes: the bus graph for the audio thread,
// and the ducking rules and the snapshots for the game thread
// (docs/adr/0010-bus-graph-filters-and-limiter.md). A reload makes a new one
// that goes on from the state of the one before
// (docs/adr/0017-hot-reload.md).
#pragma once

#include "core/bus_graph.hpp"
#include "core/diagnostics.hpp"
#include "core/ducking.hpp"
#include "core/effects.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/mix_names.hpp"
#include "core/plugins.hpp"
#include "core/reverb.hpp"
#include "core/snapshots.hpp"
#include "data/mix_reader.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace rakit::audio {

// The output format, and the frames of the bus ramps.
struct MixFormat {
    double sample_rate = 0.0;
    std::uint32_t channel_count = 2;
    std::uint32_t ramp_frames = 1;
};

// A reverb with its work memory. The graphs of two loads share it when its
// room did not change, so that its echoes play on. The audio thread uses the
// reverb, and the game thread all other members.
struct SharedReverb {
    Reverb reverb;
    std::span<float> samples;
    ReverbSettings settings;
    // The number of MixData that have it.
    std::uint32_t users = 1;
};

// An effect of an effect plug-in. The graphs of two loads share it when its
// type and its place stay, so that its state goes on. Only the game thread
// uses it; the audio thread uses the effect through the graphs.
struct SharedEffect {
    EffectType* type = nullptr;
    void* effect = nullptr;
    // The number of MixData that have it.
    std::uint32_t users = 1;
};

class MixData {
  public:
    // What a new MixData comes from.
    struct Source {
        const data::MixDefinition* definition = nullptr;
        // They have all names of `definition`.
        const MixNames* bus_names = nullptr;
        const MixNames* snapshot_names = nullptr;
        // The last one whose graph went to the audio thread, or null. The new
        // graph takes the state of that graph over.
        const MixData* sent = nullptr;
        // The one that the new one replaces, or null: the new one goes on
        // with its ducking and its snapshots.
        const MixData* last = nullptr;
        // The effect plug-ins of the context, which the effects of
        // `definition` name by index.
        std::span<EffectType* const> effect_types;
        // Gets an error when an effect plug-in does not make an effect.
        const DiagnosticSink* sink = nullptr;
    };

    // Makes the data of `source`, with memory of RKAU_MEMORY_TAG_MIX.
    [[nodiscard]] static std::expected<MixData*, Error>
    create(const HostAllocator& allocator, const MixFormat& format, const Source& source) noexcept;
    // Releases `mix` from create(). The audio thread must not use its graph
    // any more.
    static void destroy(MixData* mix) noexcept;

    explicit MixData(const HostAllocator& allocator) noexcept : allocator_(allocator) {}
    ~MixData();
    MixData(const MixData&) = delete;
    MixData& operator=(const MixData&) = delete;
    MixData(MixData&&) = delete;
    MixData& operator=(MixData&&) = delete;

    [[nodiscard]] std::uint32_t bus_count() const noexcept {
        return static_cast<std::uint32_t>(buses_.size());
    }
    // For each bus index and each snapshot index, its number in the names.
    [[nodiscard]] std::span<const std::uint32_t> bus_numbers() const noexcept {
        return std::span(bus_numbers_).first(buses_.size());
    }
    [[nodiscard]] std::span<const std::uint32_t> snapshot_numbers() const noexcept {
        return std::span(snapshot_numbers_).first(snapshots_memory_.size());
    }
    // For each bus index, the index of its parent. The master bus is its own
    // parent here.
    [[nodiscard]] std::span<const std::uint16_t> parents() const noexcept {
        return std::span(parents_).first(buses_.size());
    }
    // For each bus index, the volume of the mix file as a gain.
    [[nodiscard]] std::span<const float> file_gains() const noexcept {
        return std::span(file_gains_).first(buses_.size());
    }
    // The sends of the bus `bus`, of which the game thread reads only the
    // target and the gain.
    [[nodiscard]] std::span<const BusSend> sends(std::uint32_t bus) const noexcept {
        return buses_[bus].sends;
    }
    // The index here of the bus with the number `number`, or BusState::no_bus.
    [[nodiscard]] std::uint32_t find_bus(std::uint32_t number) const noexcept;
    // Writes for each bus index of `old` the index of the bus here, or 0 (the
    // master bus) for a bus that is gone.
    void map_buses(const MixData& old, std::span<std::uint16_t> moved_buses) const noexcept;

    // The graph. After the command that gives it to the audio thread, only
    // that thread uses it.
    [[nodiscard]] BusGraph& graph() noexcept { return graph_; }
    [[nodiscard]] Ducking& ducking() noexcept { return ducking_; }
    [[nodiscard]] const Ducking& ducking() const noexcept { return ducking_; }
    [[nodiscard]] Snapshots& snapshots() noexcept { return snapshots_; }

    // For the list of the mixes whose graphs the audio thread can still use:
    // puts this one in front of `next`. The audio thread does not use its
    // graph any more after it took `graph_count` graphs.
    void retire(MixData* next, std::uint32_t graph_count) noexcept {
        next_ = next;
        free_after_ = graph_count;
    }
    [[nodiscard]] MixData*& next() noexcept { return next_; }
    [[nodiscard]] std::uint32_t free_after() const noexcept { return free_after_; }

  private:
    // The parts of create().
    [[nodiscard]] std::expected<void, Error> make(const MixFormat& format,
                                                  const Source& source) noexcept;
    [[nodiscard]] std::expected<void, Error> make_ducking(const Source& source,
                                                          const MixFormat& format) noexcept;
    [[nodiscard]] std::expected<void, Error> make_snapshots(const Source& source,
                                                            const MixFormat& format) noexcept;
    void make_buses(const Source& source, const MixFormat& format) noexcept;
    [[nodiscard]] std::expected<void, Error> make_sends(const Source& source) noexcept;
    // The first bus on both ways to the output: from `bus` and from `target`.
    [[nodiscard]] std::uint32_t find_join(std::uint32_t bus, std::uint32_t target) const noexcept;
    [[nodiscard]] std::expected<void, Error> make_reverbs(const Source& source,
                                                          const MixFormat& format) noexcept;
    [[nodiscard]] std::expected<SharedReverb*, Error>
    make_reverb(const ReverbSettings& settings, const MixFormat& format) const noexcept;
    [[nodiscard]] std::expected<void, Error> make_effects(const Source& source,
                                                          const MixFormat& format) noexcept;
    // The effect for the item `index` of the effects of `source`, on the bus
    // with the index `bus` as the effect `place` of its list.
    [[nodiscard]] std::expected<void, Error> make_effect(const Source& source,
                                                         const MixFormat& format, std::uint32_t bus,
                                                         std::uint32_t place,
                                                         std::size_t index) noexcept;
    // The level of the rule between the buses with the numbers `when` and
    // `target` after `earlier` other ones, or 0 with no such rule.
    [[nodiscard]] double ducking_level(std::uint32_t when, std::uint32_t target,
                                       std::ptrdiff_t earlier) const noexcept;
    // True when the way of the sound through the buses of `sent` is not here
    // any more, so that the change clicks without a fade of the output.
    [[nodiscard]] bool changes_way(const MixData& sent) const noexcept;
    [[nodiscard]] bool changes_way(const MixData& sent, std::uint32_t sent_bus) const noexcept;

    HostAllocator allocator_;
    BusGraph graph_;
    Ducking ducking_;
    Snapshots snapshots_;
    MixData* next_ = nullptr;
    std::uint32_t free_after_ = 0;
    // The state of each bus, for the audio thread, and the work memory of
    // each bus other than the master bus.
    std::span<BusState> buses_;
    std::span<float> buffers_;
    Limiter* limiter_ = nullptr;
    // The sends of all buses.
    std::span<BusSend> sends_;
    // The reverb of each bus, or null.
    std::array<SharedReverb*, data::max_buses> reverbs_{};
    // The effect plug-ins of all buses, and their settings: one item for each
    // effect of the definition, and max_effect_settings settings for each.
    std::span<SharedEffect*> shared_effects_;
    std::span<BusEffect> effects_;
    std::span<float> effect_settings_;
    // The ducking rules and the buses that they change: one entry for each
    // rule, of which the first ones are in use.
    std::span<DuckingRule> rules_;
    std::span<DuckedBus> ducked_memory_;
    // The snapshots, the values that they set, and the values of the buses
    // that they change: one entry for each value that a snapshot sets, of
    // which the first blended_count_ are in use.
    std::span<Snapshot> snapshots_memory_;
    std::span<SnapshotValue> snapshot_values_;
    std::span<BlendedValue> blended_memory_;
    std::size_t blended_count_ = 0;
    std::array<std::uint32_t, data::max_buses> bus_numbers_{};
    std::array<std::uint32_t, data::max_snapshots> snapshot_numbers_{};
    std::array<std::uint16_t, data::max_buses> parents_{};
    std::array<float, data::max_buses> file_gains_{};
    // For each bus index of the graph that this one replaces, the index of
    // the bus here, or 0 (the master bus) for a bus that is gone.
    std::array<std::uint16_t, data::max_buses> moved_buses_{};
};

} // namespace rakit::audio
