#include "rakit_audio.h"
#include "rakit_audio_debug.h"

#include "core/context.hpp"
#include "core/memory_meter.hpp"

#include <cstddef>
#include <cstring>

namespace {

using rakit::audio::Context;
using rakit::audio::MemoryMeter;

// The size of rkau_debug_memory in the first version.
constexpr std::size_t memory_first_size = sizeof(rkau_debug_memory);
// The size of rkau_debug_counters in the first version.
constexpr std::size_t counters_first_size = sizeof(rkau_debug_counters);
// The size of rkau_debug_pool_use in the first version.
constexpr std::size_t pool_use_first_size = sizeof(rkau_debug_pool_use);

// rkau_context is an opaque name for the core Context.
const Context* from_handle(const rkau_context* context) noexcept {
    return reinterpret_cast<const Context*>(context);
}

} // namespace

extern "C" rkau_result rkau_debug_get_memory(const rkau_context* context, rkau_memory_tag tag,
                                             rkau_debug_memory* out_memory) {
    if (out_memory == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    if (out_memory->struct_size < memory_first_size ||
        out_memory->struct_size > sizeof(rkau_debug_memory)) {
        return RKAU_ERROR_INVALID_STRUCT_SIZE;
    }
    rkau_debug_memory memory{};
    memory.struct_size = out_memory->struct_size;
    // On failure, the output gets zero values (docs/c-api-rules.md, rule 5.2).
    rkau_result result = RKAU_ERROR_INVALID_ARGUMENT;
    if (context != nullptr && tag < MemoryMeter::tag_count) {
        const MemoryMeter::Stats values =
            MemoryMeter::of(from_handle(context)->allocator().callbacks()).stats(tag);
        memory.current_bytes = values.current;
        memory.peak_bytes = values.peak;
        result = RKAU_OK;
    }
    // Write only the fields that the struct of the host has.
    std::memcpy(out_memory, &memory, out_memory->struct_size);
    return result;
}

extern "C" rkau_result rkau_debug_get_counters(const rkau_context* context,
                                               rkau_debug_counters* out_counters) {
    if (out_counters == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    if (out_counters->struct_size < counters_first_size ||
        out_counters->struct_size > sizeof(rkau_debug_counters)) {
        return RKAU_ERROR_INVALID_STRUCT_SIZE;
    }
    rkau_debug_counters counters{};
    counters.struct_size = out_counters->struct_size;
    rkau_result result = RKAU_ERROR_INVALID_ARGUMENT;
    if (context != nullptr) {
        const Context* core = from_handle(context);
        counters.stream_underruns = core->stream_underruns();
        counters.dropped_markers = core->dropped_markers();
        result = RKAU_OK;
    }
    std::memcpy(out_counters, &counters, out_counters->struct_size);
    return result;
}

extern "C" rkau_result rkau_debug_get_pool(const rkau_context* context, rkau_debug_pool pool,
                                           rkau_debug_pool_use* out_use) {
    if (out_use == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    if (out_use->struct_size < pool_use_first_size ||
        out_use->struct_size > sizeof(rkau_debug_pool_use)) {
        return RKAU_ERROR_INVALID_STRUCT_SIZE;
    }
    rkau_debug_pool_use use{};
    use.struct_size = out_use->struct_size;
    rkau_result result = RKAU_ERROR_INVALID_ARGUMENT;
    if (context != nullptr && pool < rakit::audio::pool_count) {
        const rakit::audio::PoolUse values =
            from_handle(context)->pool_use(static_cast<rakit::audio::Pool>(pool));
        use.size = values.size;
        use.used = values.used;
        use.peak_used = values.peak_used;
        use.bytes = values.bytes;
        result = RKAU_OK;
    }
    std::memcpy(out_use, &use, out_use->struct_size);
    return result;
}
