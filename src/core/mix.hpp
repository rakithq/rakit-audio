// The mix of a context on the game thread: the buses of the mix file, their
// names and pauses, and the bus graph that goes to the audio thread
// (docs/adr/0010-bus-graph-filters-and-limiter.md).
#pragma once

#include "core/bus_graph.hpp"
#include "core/command_queue.hpp"
#include "core/diagnostics.hpp"
#include "core/ducking.hpp"
#include "core/effects.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/name_index.hpp"
#include "core/snapshots.hpp"
#include "data/mix_reader.hpp"
#include "rakit_audio.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

// A list of names in one block of memory.
struct NameList {
    // The names, one after the other, and where each one starts: `count` + 1
    // offsets.
    char* text = nullptr;
    std::size_t text_size = 0;
    std::uint32_t* offsets = nullptr;
    std::size_t count = 0;

    [[nodiscard]] std::string_view operator[](std::size_t index) const noexcept {
        return {text + offsets[index], offsets[index + 1] - offsets[index]};
    }
};

// The memory of a loaded mix, from the host allocator with
// RKAU_MEMORY_TAG_MIX.
struct MixMemory {
    // The state of each bus, for the audio thread.
    BusState* buses = nullptr;
    std::size_t bus_count = 0;
    // The work memory of each bus other than the master bus, for the audio
    // thread.
    float* buffers = nullptr;
    std::size_t buffer_size = 0;
    Limiter* limiter = nullptr;
    // The sends of all buses.
    BusSend* sends = nullptr;
    std::size_t send_count = 0;
    // The work memory of the reverbs, which the buses own, for the audio
    // thread.
    float* reverb_samples = nullptr;
    std::size_t reverb_size = 0;
    // The ducking rules, for the game thread, and the buses that they
    // change: `rule_count` entries, of which the first `ducked_count` are in
    // use.
    DuckingRule* rules = nullptr;
    DuckedBus* ducked_buses = nullptr;
    std::size_t rule_count = 0;
    std::size_t ducked_count = 0;
    // The snapshots and the values that they set, for the game thread, and
    // the values of the buses that they change: `snapshot_value_count`
    // entries, of which the first `blended_count` are in use.
    Snapshot* snapshots = nullptr;
    std::size_t snapshot_count = 0;
    SnapshotValue* snapshot_values = nullptr;
    BlendedValue* blended_values = nullptr;
    std::size_t snapshot_value_count = 0;
    std::size_t blended_count = 0;
    NameList bus_names;
    NameList snapshot_names;
};

class Mix {
  public:
    // The result of bus_index() for a name that the mix does not have.
    static constexpr std::uint32_t no_bus = 0xFFFFFFFFU;

    Mix(const HostAllocator& allocator, std::uint32_t sample_rate,
        std::uint32_t channel_count) noexcept;
    ~Mix();
    Mix(const Mix&) = delete;
    Mix& operator=(const Mix&) = delete;
    Mix(Mix&&) = delete;
    Mix& operator=(Mix&&) = delete;

    // The frames of the bus ramps at the sample rate of the context.
    [[nodiscard]] std::uint32_t ramp_frames() const noexcept { return ramp_frames_; }
    [[nodiscard]] bool loaded() const noexcept { return loaded_; }

    // Loads the mix file at `path` through `files`, and gives each warning
    // and error about it to `sink`. The new buses go to the audio thread at
    // the next send_commands(). On failure, nothing changes. Gives
    // Error::invalid_argument when a mix is loaded already or there is no
    // file interface, Error::file_read when the host cannot give the file,
    // Error::invalid_file when the file has an error, and
    // Error::out_of_memory.
    [[nodiscard]] std::expected<void, Error> load(std::string_view path,
                                                  const rkau_file_interface& files,
                                                  const DiagnosticSink& sink) noexcept;

    // The index of the bus with `name` in the bus graph, or no_bus. Before
    // a mix loads, there is only the master bus.
    [[nodiscard]] std::uint32_t bus_index(std::string_view name) const noexcept;

    // The id of the bus with `name`: its index plus 1, so that 0 is never
    // an id. Gives Error::not_found for another name.
    [[nodiscard]] std::expected<std::uint32_t, Error> find(std::string_view name) const noexcept;

    // Pauses or resumes the bus with `bus_id` at the next send_commands().
    // Gives Error::invalid_argument for an id that find() never gave.
    [[nodiscard]] std::expected<void, Error> set_paused(std::uint32_t bus_id, bool paused) noexcept;

    // For each bus index, whether the game paused the bus or a parent of
    // it, with the pauses of set_paused() that wait for the next
    // send_commands() too. The view stays valid for the life of the mix.
    [[nodiscard]] std::span<const bool> paused_buses() const noexcept { return paused_buses_; }

    // For each bus index, the gain from a voice on the bus to the output, on
    // the loudest way through the parents and the sends: the volumes of the
    // buses, with the snapshots and the ducking of the last steps, and the
    // levels of the sends. The view stays valid until the next call.
    [[nodiscard]] std::span<const float> find_bus_gains() noexcept;

    // Sends the new bus graph and the pause changes to the audio thread, in
    // this order. Gives false when the queue is full: the rest waits for the
    // next call, and the caller must not send commands that use the new
    // buses before it.
    [[nodiscard]] bool send_commands(CommandQueue& commands) noexcept;

    // True when the mix has ducking rules: step_ducking() does nothing
    // without them.
    [[nodiscard]] bool has_ducking() const noexcept { return !ducking_.empty(); }

    // Moves the ducking rules over `seconds` of game time. `playing` tells
    // for each bus index whether a sound plays on the bus itself; this call
    // also marks the buses above it.
    void step_ducking(std::span<bool> playing, double seconds) noexcept;

    // The id of the snapshot with `name`, never 0. Gives Error::not_found for
    // another name.
    [[nodiscard]] std::expected<std::uint32_t, Error>
    find_snapshot(std::string_view name) const noexcept;

    // Turns the snapshot with `snapshot_id` on or off. Its fade starts at the
    // next step_snapshots(). Gives Error::invalid_argument for an id that
    // find_snapshot() never gave.
    [[nodiscard]] std::expected<void, Error> set_snapshot_active(std::uint32_t snapshot_id,
                                                                 bool active) noexcept;

    // Moves the fades of the snapshots over `seconds` of game time.
    void step_snapshots(double seconds) noexcept { snapshots_.step(seconds); }

    // Sends the values of the ducking and the snapshots that changed to the
    // audio thread, after a send_commands() that gave true. Gives false when
    // the queue is full: the rest waits for the next call.
    bool send_values(CommandQueue& commands) noexcept {
        return ducking_.send_commands(commands) && snapshots_.send_commands(commands);
    }

  private:
    // Sets paused_buses_ from wanted_paused_ and the parents.
    void find_paused_buses() noexcept;

    // The name at a position of a list, for a name index.
    struct NameOf {
        const NameList* names;
        std::string_view operator()(std::uint32_t position) const noexcept {
            return (*names)[position];
        }
    };

    // Makes the memory of the buses of `definition` in `memory`, and fills
    // it.
    [[nodiscard]] std::expected<void, Error> make(const data::MixDefinition& definition,
                                                  MixMemory& memory) const noexcept;
    // The parts of make(): the sends and the reverbs of the buses, the
    // ducking rules, the snapshots, and a list of names.
    [[nodiscard]] std::expected<void, Error> make_sends(const data::MixDefinition& definition,
                                                        MixMemory& memory) const noexcept;
    [[nodiscard]] std::expected<void, Error> make_reverbs(const data::MixDefinition& definition,
                                                          MixMemory& memory) const noexcept;
    [[nodiscard]] std::expected<void, Error> make_ducking(const data::MixDefinition& definition,
                                                          MixMemory& memory) const noexcept;
    [[nodiscard]] std::expected<void, Error> make_snapshots(const data::MixDefinition& definition,
                                                            MixMemory& memory) const noexcept;
    template <class Definition>
    [[nodiscard]] std::expected<void, Error> make_names(std::span<const Definition> definitions,
                                                        NameList& names) const noexcept;
    void release_names(const NameList& names) const noexcept;
    void release(MixMemory& memory) const noexcept;

    HostAllocator allocator_;
    double sample_rate_;
    std::uint32_t channel_count_;
    std::uint32_t ramp_frames_;
    MixMemory memory_;
    NameIndex<NameOf> names_;
    NameIndex<NameOf> snapshot_names_;
    // The buses of the loaded mix. The audio thread owns it after the
    // command that gives it.
    BusGraph graph_;
    Ducking ducking_;
    Snapshots snapshots_;
    bool loaded_ = false;
    // The graph waits for the next send_commands().
    bool graph_waits_ = false;
    std::uint32_t bus_count_ = 1;
    // The pause that the game wants for each bus, and the last pause that
    // went to the audio thread.
    std::array<bool, data::max_buses> wanted_paused_{};
    std::array<bool, data::max_buses> sent_paused_{};
    bool pauses_changed_ = false;
    // The parent of each bus, for the game thread, and the pause of each bus
    // from its own pause and the pauses of its parents.
    std::array<std::uint16_t, data::max_buses> parents_{};
    std::array<bool, data::max_buses> paused_buses_{};
    // The volume of each bus in the mix file, as a gain, and the result of
    // find_bus_gains().
    std::array<float, data::max_buses> file_gains_{1.0F};
    std::array<float, data::max_buses> bus_gains_{};
};

} // namespace rakit::audio
