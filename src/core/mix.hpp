// The mix of a context on the game thread: the buses of the mix file, their
// names and pauses, and the bus graph that goes to the audio thread
// (docs/adr/0010-bus-graph-filters-and-limiter.md). A reload makes a new
// graph that goes on from the old one (docs/adr/0017-hot-reload.md).
#pragma once

#include "core/array.hpp"
#include "core/command_queue.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/mix_data.hpp"
#include "core/mix_names.hpp"
#include "core/plugins.hpp"
#include "data/mix_reader.hpp"
#include "rakit_audio.h"

#include <array>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

class Mix {
  public:
    // The result of bus_index() for a name that the mix does not have.
    static constexpr std::uint32_t no_bus = 0xFFFFFFFFU;

    // `plugins` has the effect plug-ins that the mix files can use. It must
    // stay valid while the mix exists.
    Mix(const HostAllocator& allocator, std::uint32_t sample_rate, std::uint32_t channel_count,
        PluginRegistry& plugins) noexcept;
    ~Mix();
    Mix(const Mix&) = delete;
    Mix& operator=(const Mix&) = delete;
    Mix(Mix&&) = delete;
    Mix& operator=(Mix&&) = delete;

    // The frames of the bus ramps at the sample rate of the context.
    [[nodiscard]] std::uint32_t ramp_frames() const noexcept { return format_.ramp_frames; }
    [[nodiscard]] bool loaded() const noexcept { return data_ != nullptr; }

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

    // The path of the loaded mix file, and whether `path` is this path.
    [[nodiscard]] std::string_view path() const noexcept {
        return {path_.span().data(), path_.size()};
    }
    [[nodiscard]] bool is_file(std::string_view path) const noexcept {
        return loaded() && path == this->path();
    }

    // Loads the mix file again. The names that it still has keep their ids,
    // their pauses, their active snapshots and the state of their sound, but
    // they can get another index. Gives the errors of load().
    [[nodiscard]] std::expected<void, Error> reload(const rkau_file_interface& files,
                                                    const DiagnosticSink& sink) noexcept {
        return load_data(path(), files, sink);
    }

    // The index that the bus with the index `bus` before the last reload() has
    // now, or 0 for a bus that is gone.
    [[nodiscard]] std::uint32_t moved_bus(std::uint32_t bus) const noexcept {
        return std::span(moved_buses_)[bus];
    }

    // The index of the bus with `name` in the bus graph, or no_bus. Before
    // a mix loads, there is only the master bus.
    [[nodiscard]] std::uint32_t bus_index(std::string_view name) const noexcept;

    // The id of the bus with `name`, never 0. Gives Error::not_found for
    // another name.
    [[nodiscard]] std::expected<std::uint32_t, Error> find(std::string_view name) const noexcept;

    // Pauses or resumes the bus with `bus_id` at the next send_commands(). A
    // bus that a reload removed keeps the pause until it is back. Gives
    // Error::invalid_argument for an id that find() never gave.
    [[nodiscard]] std::expected<void, Error> set_paused(std::uint32_t bus_id, bool paused) noexcept;

    // Moves the player volume of the bus with `bus_id` to `gain` at the next
    // send_commands(). A bus that a reload removed keeps it until it is back.
    // Gives Error::invalid_argument for an id that find() never gave.
    [[nodiscard]] std::expected<void, Error> set_player_volume(std::uint32_t bus_id,
                                                               float gain) noexcept;
    // The player volume of the bus with `bus_id`, also of a bus that a reload
    // removed, or Error::invalid_argument for an id that find() never gave.
    [[nodiscard]] std::expected<float, Error>
    player_volume_of_id(std::uint32_t bus_id) const noexcept;
    // The player volume of the bus with the index `bus`.
    [[nodiscard]] float player_volume(std::uint32_t bus) const noexcept {
        return loaded() ? bus_names_[data_->bus_numbers()[bus]].player_volume
                        : master_player_volume_;
    }

    // For each bus index, whether the game paused the bus or a parent of
    // it, with the pauses of set_paused() that wait for the next
    // send_commands() too. The view stays valid for the life of the mix.
    [[nodiscard]] std::span<const bool> paused_buses() const noexcept { return paused_buses_; }

    // For each bus index, the gain from a voice on the bus to the output, on
    // the loudest way through the parents and the sends: the volumes of the
    // buses, with the snapshots and the ducking of the last steps and the
    // player volumes, and the levels of the sends. The view stays valid until the next call.
    [[nodiscard]] std::span<const float> find_bus_gains() noexcept;
    // The buses of the mix of now: 1 for the master bus with no mix.
    [[nodiscard]] std::uint32_t bus_count() const noexcept {
        return loaded() ? data_->bus_count() : 1;
    }
    // Writes the gains of find_bus_gains() to `gains`, which has bus_count()
    // items, and changes nothing.
    void compute_bus_gains(std::span<float> gains) const noexcept;
    // The index of the bus with `bus_id` in the mix of now, MixNames::none
    // for a bus that the mix of now does not have, or Error::invalid_argument
    // for an id that find() never gave.
    [[nodiscard]] std::expected<std::uint32_t, Error>
    index_of_id(std::uint32_t bus_id) const noexcept;
    // Sets `inside` for each bus index: true for the bus with `bus_id` and the
    // buses below it, and for no bus when the mix of now does not have it.
    // Gives Error::invalid_argument for an id that find() never gave.
    [[nodiscard]] std::expected<void, Error>
    find_buses_below(std::uint32_t bus_id, std::span<bool> inside) const noexcept;
    // The number of the graph of the mix of now, as Mixer::graphs_taken()
    // counts it, or Error::not_found when it did not go to the mixer yet.
    [[nodiscard]] std::expected<std::uint32_t, Error> graph_number() const noexcept {
        if (data_ != sent_) {
            return std::unexpected(Error::not_found);
        }
        return graphs_sent_;
    }
    // The id and the name of the bus with the index `bus`.
    [[nodiscard]] std::uint32_t bus_id(std::uint32_t bus) const noexcept;
    [[nodiscard]] std::string_view bus_name(std::uint32_t bus) const noexcept;

    // Sends the new bus graph, the pause changes and the player volumes to the
    // audio thread, in this order. Gives false when the queue is full: the rest waits for the
    // next call, and the caller must not send commands that use the new
    // buses before it.
    [[nodiscard]] bool send_commands(CommandQueue& commands) noexcept;

    // Gives the memory of the old graphs back that the audio thread does not
    // use any more, after it took `graphs_taken` graphs
    // (Mixer::graphs_taken()).
    void release_unused(std::uint32_t graphs_taken) noexcept;

    // True when the mix has ducking rules: step_ducking() does nothing
    // without them.
    [[nodiscard]] bool has_ducking() const noexcept {
        return loaded() && !data_->ducking().empty();
    }

    // Moves the ducking rules over `seconds` of game time. `playing` tells
    // for each bus index whether a sound plays on the bus itself; this call
    // also marks the buses above it.
    void step_ducking(std::span<bool> playing, double seconds) noexcept;

    // The id of the snapshot with `name`, never 0. Gives Error::not_found for
    // another name.
    [[nodiscard]] std::expected<std::uint32_t, Error>
    find_snapshot(std::string_view name) const noexcept;

    // Turns the snapshot with `snapshot_id` on or off. Its fade starts at the
    // next step_snapshots(). A snapshot that a reload removed keeps the state
    // until it is back. Gives Error::invalid_argument for an id that
    // find_snapshot() never gave.
    [[nodiscard]] std::expected<void, Error> set_snapshot_active(std::uint32_t snapshot_id,
                                                                 bool active) noexcept;

    // Moves the fades of the snapshots over `seconds` of game time.
    void step_snapshots(double seconds) noexcept {
        if (loaded()) {
            data_->snapshots().step(seconds);
        }
    }

    // Sends the values of the ducking and the snapshots that changed to the
    // audio thread, after a send_commands() that gave true. Gives false when
    // the queue is full: the rest waits for the next call.
    bool send_values(CommandQueue& commands) noexcept {
        return !loaded() || (data_->ducking().send_commands(commands) &&
                             data_->snapshots().send_commands(commands));
    }

  private:
    // Loads the file at `path` in place of data_.
    [[nodiscard]] std::expected<void, Error> load_data(std::string_view path,
                                                       const rkau_file_interface& files,
                                                       const DiagnosticSink& sink) noexcept;
    // Makes `data` the mix of now.
    void use(MixData& data) noexcept;
    // Sends the graph of data_. Gives false when the queue is full.
    [[nodiscard]] bool send_graph(CommandQueue& commands) noexcept;

    // The parts of send_commands(). Each one gives false when the queue is
    // full.
    [[nodiscard]] bool send_pauses(CommandQueue& commands) noexcept;
    [[nodiscard]] bool send_player_volumes(CommandQueue& commands) noexcept;

    // Whether find() gave the id `bus_id` for a bus.
    [[nodiscard]] bool is_bus_id(std::uint32_t bus_id) const noexcept {
        return bus_id != 0 && bus_id <= (loaded() ? bus_names_.size() : 1);
    }
    // Whether the game paused the bus with the index `bus` itself.
    [[nodiscard]] bool wanted_pause(std::uint32_t bus) const noexcept {
        return loaded() ? bus_names_[data_->bus_numbers()[bus]].paused_or_active : master_paused_;
    }
    // Sets paused_buses_ from the pauses of the buses and their parents.
    void find_paused_buses() noexcept;

    HostAllocator allocator_;
    PluginRegistry* plugins_;
    MixFormat format_;
    Array<char> path_;
    MixNames bus_names_;
    MixNames snapshot_names_;
    // The mix of now, or null before the first load.
    MixData* data_ = nullptr;
    // The mix whose graph went to the audio thread last, or null: another one
    // than data_ while its graph waits for the next send_commands().
    MixData* sent_ = nullptr;
    // The mixes before sent_ whose graphs the audio thread can still use.
    MixData* retired_ = nullptr;
    std::uint32_t graphs_sent_ = 0;
    // The pause and the player volume of the master bus before the first load.
    bool master_paused_ = false;
    float master_player_volume_ = 1.0F;
    // The last pause of each bus of sent_ that went to the audio thread.
    std::array<bool, data::max_buses> sent_paused_{};
    bool pauses_changed_ = false;
    // The same for the player volumes.
    std::array<float, data::max_buses> sent_player_volumes_{};
    bool player_volumes_changed_ = false;
    std::uint32_t player_volume_ramp_frames_;
    // The pause of each bus from its own pause and the pauses of its parents.
    std::array<bool, data::max_buses> paused_buses_{};
    std::array<std::uint16_t, data::max_buses> moved_buses_{};
    // The result of find_bus_gains().
    std::array<float, data::max_buses> bus_gains_{};
};

} // namespace rakit::audio
