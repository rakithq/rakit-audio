#include "rakit_audio.h"

#include "capi/capi.hpp"
#include "core/context.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/memory_meter.hpp"
#include "core/output_format.hpp"
#include "core/stream_ring.hpp"

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>

namespace {

using rakit::audio::Context;
using rakit::audio::ContextSettings;
using rakit::audio::Error;
using rakit::audio::HostAllocator;
using rakit::audio::is_supported_channel_count;
using rakit::audio::is_supported_sample_rate;
using rakit::audio::MemoryMeter;
using rakit::audio::capi::from_handle;
using rakit::audio::capi::to_handle;
using rakit::audio::capi::to_result;

// A host built with header version `host_version` can use this library when
// the major versions are equal and, before 1.0, the minor versions are equal
// too (docs/c-api-rules.md, rule 8).
bool is_compatible_version(std::uint32_t host_version) noexcept {
    static_assert(RKAU_VERSION_MAJOR == 0, "add the rule for version 1.0 and later");
    return RKAU_VERSION_GET_MAJOR(host_version) == RKAU_VERSION_MAJOR &&
           RKAU_VERSION_GET_MINOR(host_version) == RKAU_VERSION_MINOR;
}

// The size of rkau_context_desc in the first release, which ended before
// `clock`. It never changes: the library accepts each size from this one to
// sizeof(rkau_context_desc).
constexpr std::size_t context_desc_first_size = offsetof(rkau_context_desc, clock);

// Copies the fields of a host description that its struct_size covers into a
// description of the size that this library knows. Fields that the host does
// not know are zero.
template <class Desc>
std::expected<Desc, Error> read_desc(const Desc& from_host, std::size_t first_size) noexcept {
    if (from_host.struct_size < first_size || from_host.struct_size > sizeof(Desc)) {
        return std::unexpected(Error::invalid_struct_size);
    }
    Desc out{};
    std::memcpy(&out, &from_host, from_host.struct_size);
    return out;
}

// A pool size from a description: 0 gives the default.
std::uint32_t pool_size(std::uint32_t size, std::uint32_t default_size) noexcept {
    return size == 0 ? default_size : size;
}

// True when `value` is 0 (the default) or from `low` to `high`.
bool in_range(std::uint32_t value, std::uint32_t low, std::uint32_t high) noexcept {
    return value == 0 || (value >= low && value <= high);
}

// Checks a host description and makes a context from it.
std::expected<Context*, Error> create_context(const rkau_context_desc* desc) noexcept {
    if (desc == nullptr) {
        return std::unexpected(Error::invalid_argument);
    }
    // struct_size and version come first in each version of the struct, so
    // read them before the size check: a newer host must get a version error.
    if (desc->struct_size < offsetof(rkau_context_desc, version) + sizeof(desc->version)) {
        return std::unexpected(Error::invalid_struct_size);
    }
    if (!is_compatible_version(desc->version)) {
        return std::unexpected(Error::version_mismatch);
    }
    const std::expected<rkau_context_desc, Error> settings =
        read_desc(*desc, context_desc_first_size);
    if (!settings) {
        return std::unexpected(settings.error());
    }
    if (settings->allocator.allocate == nullptr || settings->allocator.deallocate == nullptr) {
        return std::unexpected(Error::invalid_argument);
    }
    // A file interface needs both functions, or none, and a stream
    // interface all three, or none.
    if ((settings->files.load == nullptr) != (settings->files.release == nullptr)) {
        return std::unexpected(Error::invalid_argument);
    }
    const rkau_stream_interface& streams = settings->streams;
    if ((streams.open == nullptr) != (streams.read == nullptr) ||
        (streams.open == nullptr) != (streams.close == nullptr)) {
        return std::unexpected(Error::invalid_argument);
    }
    if (!in_range(settings->max_streams, 1, RKAU_MAX_POOL_SIZE) ||
        !in_range(settings->stream_block_size, RKAU_MIN_STREAM_BLOCK_SIZE,
                  RKAU_MAX_STREAM_BLOCK_SIZE) ||
        !in_range(settings->stream_blocks_ahead, RKAU_MIN_STREAM_BLOCKS_AHEAD,
                  RKAU_MAX_STREAM_BLOCKS_AHEAD) ||
        !in_range(settings->max_decoders, 1, RKAU_MAX_POOL_SIZE) ||
        !in_range(settings->decoder_memory_size, RKAU_MIN_DECODER_MEMORY_SIZE,
                  RKAU_MAX_DECODER_MEMORY_SIZE)) {
        return std::unexpected(Error::invalid_argument);
    }
    if (!is_supported_sample_rate(settings->sample_rate) ||
        !is_supported_channel_count(settings->channel_count) ||
        settings->max_voices > RKAU_MAX_POOL_SIZE || settings->max_instances > RKAU_MAX_POOL_SIZE ||
        settings->max_commands > RKAU_MAX_POOL_SIZE || settings->max_markers > RKAU_MAX_POOL_SIZE ||
        settings->max_stream_markers > RKAU_MAX_POOL_SIZE ||
        !std::isfinite(settings->speed_of_sound) || settings->speed_of_sound < 0.0F) {
        return std::unexpected(Error::invalid_argument);
    }
    // The context gets its memory through a meter, for the debug tools.
    const std::expected<rkau_allocator, Error> metered = MemoryMeter::create(settings->allocator);
    if (!metered) {
        return std::unexpected(metered.error());
    }
    const std::expected<Context*, Error> context = Context::create(
        HostAllocator(*metered),
        ContextSettings{
            .sample_rate = settings->sample_rate,
            .channel_count = settings->channel_count,
            .max_voices = pool_size(settings->max_voices, RKAU_DEFAULT_MAX_VOICES),
            .max_instances = pool_size(settings->max_instances, RKAU_DEFAULT_MAX_INSTANCES),
            .max_commands = pool_size(settings->max_commands, RKAU_DEFAULT_MAX_COMMANDS),
            .random_seed = settings->random_seed,
            .files = settings->files,
            .diagnostics = settings->diagnostics,
            .notifications = settings->notifications,
            .streams = streams,
            .max_streams = pool_size(settings->max_streams, RKAU_DEFAULT_MAX_STREAMS),
            .stream_block_size =
                pool_size(settings->stream_block_size, RKAU_DEFAULT_STREAM_BLOCK_SIZE),
            .stream_ring_blocks =
                pool_size(settings->stream_blocks_ahead, RKAU_DEFAULT_STREAM_BLOCKS_AHEAD) + 1,
            .max_decoders = pool_size(settings->max_decoders, RKAU_DEFAULT_MAX_DECODERS),
            .decoder_memory_size =
                pool_size(settings->decoder_memory_size, RKAU_DEFAULT_DECODER_MEMORY_SIZE),
            .max_markers = pool_size(settings->max_markers, RKAU_DEFAULT_MAX_MARKERS),
            .max_stream_markers =
                pool_size(settings->max_stream_markers, RKAU_DEFAULT_MAX_STREAM_MARKERS),
            .speed_of_sound =
                static_cast<double>(settings->speed_of_sound == 0.0F ? RKAU_DEFAULT_SPEED_OF_SOUND
                                                                     : settings->speed_of_sound),
            .clock = settings->clock,
        });
    if (!context) {
        MemoryMeter::destroy(*metered);
    }
    return context;
}

} // namespace

extern "C" rkau_result rkau_context_create(const rkau_context_desc* desc,
                                           rkau_context** out_context) {
    if (out_context == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_context = nullptr;
    const std::expected<Context*, Error> context = create_context(desc);
    if (!context) {
        return to_result(context.error());
    }
    *out_context = to_handle(*context);
    return RKAU_OK;
}

extern "C" rkau_result rkau_context_destroy(rkau_context* context) {
    if (context == nullptr) {
        return RKAU_OK;
    }
    // A load, an update or a destroy that calls a host callback (diagnostics,
    // notifications, streams) still uses the context, and the host can
    // still write a stream read into its memory.
    const Context* core = from_handle(context);
    if (core->is_loading() || core->is_busy() || core->has_pending_reads()) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const rkau_allocator metered = core->allocator().callbacks();
    Context::destroy(from_handle(context));
    MemoryMeter::destroy(metered);
    return RKAU_OK;
}

extern "C" rkau_result rkau_context_render(rkau_context* context, float* out_frames,
                                           std::uint32_t frame_count) {
    if (context == nullptr || (out_frames == nullptr && frame_count > 0)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    from_handle(context)->render(out_frames, frame_count);
    return RKAU_OK;
}

extern "C" rkau_result rkau_context_update(rkau_context* context, float delta_seconds) {
    if (context == nullptr || !std::isfinite(delta_seconds) || delta_seconds < 0.0F ||
        from_handle(context)->is_busy()) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> updated =
        from_handle(context)->update(static_cast<double>(delta_seconds));
    return updated ? RKAU_OK : to_result(updated.error());
}

extern "C" rkau_result rkau_context_set_mono(rkau_context* context, std::uint32_t mono) {
    if (context == nullptr || mono > 1) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    from_handle(context)->set_mono(mono == 1);
    return RKAU_OK;
}

extern "C" rkau_result rkau_context_set_output_delay(rkau_context* context, float seconds) {
    if (context == nullptr || !std::isfinite(seconds) || seconds < 0.0F ||
        seconds > RKAU_MAX_OUTPUT_DELAY) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    from_handle(context)->set_output_delay(static_cast<double>(seconds));
    return RKAU_OK;
}

extern "C" rkau_result rkau_stream_read_complete(rkau_stream_request* request, rkau_result result,
                                                 std::size_t size) {
    if (request == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    // The request is the state of a block of a stream ring
    // (SourcePool::send_reads).
    auto* state = reinterpret_cast<std::atomic<std::uint64_t>*>(request);
    const std::expected<void, Error> completed =
        rakit::audio::complete_stream_read(*state, result == RKAU_OK, size);
    return completed ? RKAU_OK : to_result(completed.error());
}
