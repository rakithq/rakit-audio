#include "rakit_audio.h"
#include "rakit_audio_debug.h"

#include "capi/capi.hpp"
#include "core/bus_meter.hpp"
#include "core/context.hpp"
#include "core/debug_data.hpp"
#include "core/decibels.hpp"
#include "core/error.hpp"
#include "core/memory_meter.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>

namespace {

using rakit::audio::BusMeter;
using rakit::audio::Context;
using rakit::audio::DebugSettings;
using rakit::audio::MemoryMeter;
using rakit::audio::nanoseconds_per_microsecond;
using rakit::audio::nanoseconds_per_second;
using rakit::audio::RenderTimes;
using rakit::audio::capi::from_handle;

// The size of rkau_debug_memory in the first version.
constexpr std::size_t memory_first_size = sizeof(rkau_debug_memory);
// The size of rkau_debug_counters in the first version.
constexpr std::size_t counters_first_size = sizeof(rkau_debug_counters);
// The size of rkau_debug_pool_use in the first version.
constexpr std::size_t pool_use_first_size = sizeof(rkau_debug_pool_use);
// The sizes of rkau_debug_desc and rkau_debug_render_times in the first
// version.
constexpr std::size_t debug_desc_first_size = sizeof(rkau_debug_desc);
constexpr std::size_t render_times_first_size = sizeof(rkau_debug_render_times);
// The size of rkau_debug_bus_levels in the first version.
constexpr std::size_t bus_levels_first_size = offsetof(rkau_debug_bus_levels, player_volume);
// The size of rkau_debug_voice in the first version.
constexpr std::size_t voice_first_size = sizeof(rkau_debug_voice);

// The C row of a live instance.
rkau_debug_voice to_row(const Context::DebugVoice& voice) noexcept {
    rkau_debug_voice row{};
    row.state = rakit::audio::capi::to_state(voice.state);
    row.instance = voice.handle;
    row.event = voice.event;
    row.bus = voice.bus;
    row.event_name = voice.event_name.data();
    row.event_name_length = voice.event_name.size();
    row.bus_name = voice.bus_name.data();
    row.bus_name_length = voice.bus_name.size();
    row.priority = voice.priority;
    row.spatial = voice.spatial ? 1U : 0U;
    constexpr float silence_db = RKAU_DEBUG_SILENCE_DB;
    row.loudness_db = rakit::audio::db_of_gain(voice.loudness, silence_db);
    row.play_seconds = voice.play_seconds;
    row.position = rkau_vector3{
        .x = static_cast<float>(voice.position.x),
        .y = static_cast<float>(voice.position.y),
        .z = static_cast<float>(voice.position.z),
    };
    return row;
}

// The C render times of the values of the core.
rkau_debug_render_times to_render_times(const RenderTimes& values,
                                        std::uint32_t sample_rate) noexcept {
    rkau_debug_render_times times{};
    times.last_frames = values.last_frames;
    times.last_microseconds = static_cast<float>(static_cast<double>(values.last_nanoseconds) /
                                                 nanoseconds_per_microsecond);
    times.window_calls = values.window_calls;
    if (values.window_calls == 0) {
        return times;
    }
    times.average_microseconds = static_cast<float>(
        static_cast<double>(values.window_nanoseconds) /
        (static_cast<double>(values.window_calls) * nanoseconds_per_microsecond));
    times.max_microseconds = static_cast<float>(static_cast<double>(values.max_nanoseconds) /
                                                nanoseconds_per_microsecond);
    times.average_load = static_cast<float>(
        static_cast<double>(values.window_nanoseconds) * static_cast<double>(sample_rate) /
        (static_cast<double>(values.window_frames) * nanoseconds_per_second));
    times.max_load = static_cast<float>(values.max_load);
    return times;
}

// Writes the output struct `out` of the host: checks its struct_size, then
// lets `fill(values)` set the values and give the result. On failure, all
// fields after struct_size are zero (docs/c-api-rules.md, rule 5.2). Writes
// only the fields that the struct of the host has (rule 4.3): with a bad
// struct_size, the bytes that both it and the struct of the library cover.
template <class Out, class Fill>
rkau_result write_output(Out* out, std::size_t first_size, const Fill& fill) noexcept {
    if (out == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    if (out->struct_size < first_size || out->struct_size > sizeof(Out)) {
        constexpr std::size_t fields = sizeof(out->struct_size);
        const std::size_t covered = std::min<std::size_t>(out->struct_size, sizeof(Out));
        if (covered > fields) {
            std::memset(reinterpret_cast<unsigned char*>(out) + fields, 0, covered - fields);
        }
        return RKAU_ERROR_INVALID_STRUCT_SIZE;
    }
    Out values{};
    const rkau_result result = fill(values);
    if (result != RKAU_OK) {
        values = Out{};
    }
    values.struct_size = out->struct_size;
    std::memcpy(out, &values, out->struct_size);
    return result;
}

} // namespace

extern "C" rkau_result rkau_debug_get_memory(const rkau_context* context, rkau_memory_tag tag,
                                             rkau_debug_memory* out_memory) {
    return write_output(
        out_memory, memory_first_size, [&](rkau_debug_memory& memory) -> rkau_result {
            if (context == nullptr || tag >= MemoryMeter::tag_count) {
                return RKAU_ERROR_INVALID_ARGUMENT;
            }
            const MemoryMeter::Stats values =
                MemoryMeter::of(from_handle(context)->allocator().callbacks()).stats(tag);
            memory.current_bytes = values.current;
            memory.peak_bytes = values.peak;
            return RKAU_OK;
        });
}

extern "C" rkau_result rkau_debug_get_counters(const rkau_context* context,
                                               rkau_debug_counters* out_counters) {
    return write_output(out_counters, counters_first_size,
                        [&](rkau_debug_counters& counters) -> rkau_result {
                            if (context == nullptr) {
                                return RKAU_ERROR_INVALID_ARGUMENT;
                            }
                            const Context* core = from_handle(context);
                            counters.stream_underruns = core->stream_underruns();
                            counters.dropped_markers = core->dropped_markers();
                            return RKAU_OK;
                        });
}

extern "C" rkau_result rkau_debug_get_pool(const rkau_context* context, rkau_debug_pool pool,
                                           rkau_debug_pool_use* out_use) {
    return write_output(out_use, pool_use_first_size, [&](rkau_debug_pool_use& use) -> rkau_result {
        if (context == nullptr || pool >= rakit::audio::pool_count) {
            return RKAU_ERROR_INVALID_ARGUMENT;
        }
        const rakit::audio::PoolUse values =
            from_handle(context)->pool_use(static_cast<rakit::audio::Pool>(pool));
        use.size = values.size;
        use.used = values.used;
        use.peak_used = values.peak_used;
        use.bytes = values.bytes;
        return RKAU_OK;
    });
}

extern "C" rkau_result rkau_debug_enable(rkau_context* context, const rkau_debug_desc* desc) {
    if (context == nullptr || desc == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    if (desc->struct_size < debug_desc_first_size || desc->struct_size > sizeof(rkau_debug_desc)) {
        return RKAU_ERROR_INVALID_STRUCT_SIZE;
    }
    rkau_debug_desc settings{};
    std::memcpy(&settings, desc, desc->struct_size);
    if ((settings.flags & ~RKAU_U32(RKAU_DEBUG_ALL)) != 0 ||
        ((settings.flags & RKAU_DEBUG_RENDER_TIMES) != 0 && settings.clock.now == nullptr)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, rakit::audio::Error> enabled = from_handle(context)->enable_debug(
        DebugSettings{.flags = settings.flags, .clock = settings.clock, .meter = nullptr});
    return enabled ? RKAU_OK : rakit::audio::capi::to_result(enabled.error());
}

extern "C" rkau_result rkau_debug_get_render_times(const rkau_context* context,
                                                   rkau_debug_render_times* out_times) {
    return write_output(out_times, render_times_first_size,
                        [&](rkau_debug_render_times& times) -> rkau_result {
                            if (context == nullptr) {
                                return RKAU_ERROR_INVALID_ARGUMENT;
                            }
                            const Context* core = from_handle(context);
                            times = to_render_times(core->render_times(), core->sample_rate());
                            return RKAU_OK;
                        });
}

extern "C" rkau_result rkau_debug_get_bus_levels(const rkau_context* context, rkau_bus_id bus,
                                                 rkau_debug_bus_levels* out_levels) {
    return write_output(out_levels, bus_levels_first_size,
                        [&](rkau_debug_bus_levels& levels) -> rkau_result {
                            if (context == nullptr) {
                                return RKAU_ERROR_INVALID_ARGUMENT;
                            }
                            const Context* core = from_handle(context);
                            const std::expected<BusMeter::Levels, rakit::audio::Error> values =
                                core->bus_levels(bus);
                            if (!values) {
                                return rakit::audio::capi::to_result(values.error());
                            }
                            levels.player_volume = core->bus_volume(bus).value_or(1.0F);
                            levels.channel_count = core->channel_count();
                            std::ranges::copy(values->peak, std::span(levels.peak).begin());
                            std::ranges::copy(values->rms, std::span(levels.rms).begin());
                            return RKAU_OK;
                        });
}

extern "C" rkau_result rkau_debug_get_voices(const rkau_context* context, rkau_debug_voice* voices,
                                             std::uint32_t capacity, std::uint32_t* out_count) {
    if (out_count == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_count = 0;
    if (context == nullptr || (voices == nullptr && capacity > 0)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::size_t stride = capacity > 0 ? voices->struct_size : 0;
    if (capacity > 0 && (stride < voice_first_size || stride > sizeof(rkau_debug_voice))) {
        return RKAU_ERROR_INVALID_STRUCT_SIZE;
    }
    // The items have the size of the host, which can be less than the size
    // here.
    auto* items = reinterpret_cast<unsigned char*>(voices);
    std::uint32_t written = 0;
    *out_count = from_handle(context)->visit_debug_voices([&](const Context::DebugVoice& voice) {
        if (written == capacity) {
            return;
        }
        rkau_debug_voice row = to_row(voice);
        row.struct_size = static_cast<std::uint32_t>(stride);
        std::memcpy(items + (written * stride), &row, stride);
        ++written;
    });
    return RKAU_OK;
}
