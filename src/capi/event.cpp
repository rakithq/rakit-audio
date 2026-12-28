#include "rakit_audio.h"

#include "capi/capi.hpp"
#include "core/error.hpp"
#include "core/instance_pool.hpp"
#include "core/voice_source.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

using rakit::audio::Error;
using rakit::audio::FileLength;
using rakit::audio::capi::from_handle;
using rakit::audio::capi::to_result;

namespace {

rkau_length_kind to_kind(FileLength::Kind kind) noexcept {
    switch (kind) {
    case FileLength::Kind::unknown:
        break;
    case FileLength::Kind::exact:
        return RKAU_LENGTH_EXACT;
    case FileLength::Kind::estimate:
        return RKAU_LENGTH_ESTIMATE;
    }
    return RKAU_LENGTH_UNKNOWN;
}

} // namespace

extern "C" rkau_result rkau_event_file_load(rkau_context* context, const char* path,
                                            std::size_t path_length) {
    if (context == nullptr || (path == nullptr && path_length > 0)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> loaded =
        from_handle(context)->load_event_file(std::string_view(path, path_length));
    return loaded ? RKAU_OK : to_result(loaded.error());
}

extern "C" rkau_result rkau_event_find(rkau_context* context, const char* name,
                                       std::size_t name_length, rkau_event_id* out_event) {
    if (out_event == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_event = 0;
    if (context == nullptr || (name == nullptr && name_length > 0)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<std::uint32_t, Error> event =
        from_handle(context)->find_event(std::string_view(name, name_length));
    if (!event) {
        return to_result(event.error());
    }
    *out_event = *event;
    return RKAU_OK;
}

extern "C" rkau_result rkau_event_play(rkau_context* context, rkau_event_id event,
                                       rkau_instance* out_instance) {
    return rkau_event_play_at(context, event, 0.0, out_instance);
}

extern "C" rkau_result rkau_event_play_at(rkau_context* context, rkau_event_id event,
                                          double start_seconds, rkau_instance* out_instance) {
    if (out_instance != nullptr) {
        *out_instance = 0;
    }
    if (context == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<std::uint64_t, Error> instance =
        from_handle(context)->play_event(event, start_seconds);
    if (!instance) {
        return to_result(instance.error());
    }
    if (out_instance != nullptr) {
        *out_instance = *instance;
    }
    return RKAU_OK;
}

extern "C" rkau_result rkau_instance_stop(rkau_context* context, rkau_instance instance,
                                          float fade_seconds) {
    if (context == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> stopped =
        from_handle(context)->stop_instance(instance, fade_seconds);
    return stopped ? RKAU_OK : to_result(stopped.error());
}

extern "C" rkau_result rkau_instance_end_loop(rkau_context* context, rkau_instance instance) {
    if (context == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> ended = from_handle(context)->end_instance_loop(instance);
    return ended ? RKAU_OK : to_result(ended.error());
}

extern "C" rkau_result rkau_instance_set_paused(rkau_context* context, rkau_instance instance,
                                                std::uint32_t paused) {
    if (context == nullptr || paused > 1) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> set =
        from_handle(context)->set_instance_paused(instance, paused == 1);
    return set ? RKAU_OK : to_result(set.error());
}

extern "C" rkau_result rkau_instance_get_state(rkau_context* context, rkau_instance instance,
                                               rkau_instance_state* out_state) {
    if (out_state == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_state = RKAU_INSTANCE_STATE_ENDED;
    if (context == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<rakit::audio::InstanceState, Error> state =
        from_handle(context)->instance_state(instance);
    if (!state) {
        return to_result(state.error());
    }
    *out_state = rakit::audio::capi::to_state(*state);
    return RKAU_OK;
}

extern "C" rkau_result rkau_instance_get_length(rkau_context* context, rkau_instance instance,
                                                double* out_seconds, rkau_length_kind* out_kind) {
    if (out_seconds != nullptr) {
        *out_seconds = 0.0;
    }
    if (out_kind != nullptr) {
        *out_kind = RKAU_LENGTH_UNKNOWN;
    }
    if (context == nullptr || out_seconds == nullptr || out_kind == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<FileLength, Error> length = from_handle(context)->instance_length(instance);
    if (!length) {
        return to_result(length.error());
    }
    *out_seconds = length->seconds;
    *out_kind = to_kind(length->kind);
    return RKAU_OK;
}

extern "C" rkau_result rkau_instance_get_play_position(rkau_context* context,
                                                       rkau_instance instance,
                                                       double* out_seconds) {
    if (out_seconds == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_seconds = 0.0;
    if (context == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<double, Error> position =
        from_handle(context)->instance_play_position(instance);
    if (!position) {
        return to_result(position.error());
    }
    *out_seconds = *position;
    return RKAU_OK;
}
