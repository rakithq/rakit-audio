#pragma once

#include "codec/vorbis.hpp"
#include "core/command_queue.hpp"
#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_store.hpp"
#include "core/host_allocator.hpp"
#include "core/instance_pool.hpp"
#include "core/mixer.hpp"
#include "core/source_pool.hpp"
#include "core/stream_ring.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

// The output format, the pool sizes and the host interfaces of a context,
// after the C API layer checked them.
struct ContextSettings {
    std::uint32_t sample_rate = 0;
    std::uint32_t channel_count = 0;
    std::uint32_t max_voices = 0;
    std::uint32_t max_instances = 0;
    std::uint32_t max_commands = 0;
    rkau_file_interface files{};
    rkau_diagnostic_callback diagnostics{};
    rkau_stream_interface streams{};
    std::uint32_t max_streams = 0;
    std::uint32_t stream_block_size = 0;
    // The blocks of each stream ring: the blocks ahead plus the one that
    // plays.
    std::uint32_t stream_ring_blocks = 0;
    std::uint32_t max_decoders = 0;
    std::uint32_t decoder_memory_size = 0;
};

// The fixed-size memory of a context, from the host allocator.
struct ContextPools {
    std::span<Instance> instances;
    std::span<VoiceSlot> voices;
    std::span<std::uint32_t> free_voices;
    std::span<Command> commands;
    std::span<codec::VorbisMemoryUnit> decoders;
    std::span<std::uint32_t> free_decoders;
    std::span<StreamSlot> streams;
    std::span<StreamReader> readers;
    std::span<StreamBlock> blocks;
    std::span<std::byte> rings;
};

// All state of one context. The C API handle rkau_context points to it.
class Context {
  public:
    // Makes a context in memory from `allocator`.
    [[nodiscard]] static std::expected<Context*, Error>
    create(const HostAllocator& allocator, const ContextSettings& settings) noexcept;
    // Destroys a context from create() and releases all of its memory.
    static void destroy(Context* context) noexcept;

    Context(const HostAllocator& allocator, const ContextSettings& settings,
            const ContextPools& pools) noexcept;
    ~Context();
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&&) = delete;
    Context& operator=(Context&&) = delete;

    // True during load_event_file(), so also in its diagnostics callback.
    [[nodiscard]] bool is_loading() const noexcept { return loading_; }
    // True while the host has a stream read that it did not complete: the
    // context cannot be destroyed then.
    [[nodiscard]] bool has_pending_reads() const noexcept { return sources_.has_pending_reads(); }
    // The times that a stream had no data in time (Mixer::stream_underruns).
    [[nodiscard]] std::uint32_t stream_underruns() const noexcept {
        return mixer_.stream_underruns();
    }

    // Game thread: loads an event file and its sound files.
    [[nodiscard]] std::expected<void, Error> load_event_file(std::string_view path) noexcept;
    [[nodiscard]] std::expected<std::uint32_t, Error>
    find_event(std::string_view name) const noexcept {
        return events_.find(name);
    }
    [[nodiscard]] std::expected<std::uint64_t, Error> play_event(std::uint32_t event) noexcept;
    [[nodiscard]] std::expected<void, Error> stop_instance(std::uint64_t instance,
                                                           float fade_seconds) noexcept;
    // True during update() and destroy(), which call the host stream
    // interface: its callbacks cannot update or destroy the context then.
    [[nodiscard]] bool is_busy() const noexcept { return busy_; }
    void update() noexcept {
        busy_ = true;
        sources_.update();
        instances_.update();
        busy_ = false;
    }

    // Fills `out_frames` with the next `frame_count` frames of the output:
    // interleaved samples, one for each output channel, for each frame. It
    // never allocates and never waits, because the audio thread calls it.
    void render(float* out_frames, std::uint32_t frame_count) noexcept;

  private:
    static void report(void* user_data, const Diagnostic& diagnostic) noexcept;

    HostAllocator allocator_;
    ContextSettings settings_;
    ContextPools pools_;
    CommandQueue commands_;
    Mixer mixer_;
    SourcePool sources_;
    InstancePool instances_;
    EventStore events_;
    // The path of the file that the diagnostics are about, during a load.
    std::string_view diagnostics_file_;
    bool loading_ = false;
    bool busy_ = false;
};

} // namespace rakit::audio
