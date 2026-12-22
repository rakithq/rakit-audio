#include "rakit_audio.h"

#include "capi/capi.hpp"
#include "core/error.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

using rakit::audio::Error;
using rakit::audio::capi::from_handle;
using rakit::audio::capi::to_result;

extern "C" rkau_result rkau_music_find(rkau_context* context, const char* name,
                                       std::size_t name_length, rkau_music_id* out_music) {
    if (out_music == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_music = 0;
    if (context == nullptr || (name == nullptr && name_length > 0)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<std::uint32_t, Error> music =
        from_handle(context)->find_music(std::string_view(name, name_length));
    if (!music) {
        return to_result(music.error());
    }
    *out_music = *music;
    return RKAU_OK;
}

extern "C" rkau_result rkau_music_find_section(rkau_context* context, rkau_music_id music,
                                               const char* name, std::size_t name_length,
                                               rkau_music_section_id* out_section) {
    if (out_section == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_section = 0;
    if (context == nullptr || (name == nullptr && name_length > 0)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<std::uint32_t, Error> section =
        from_handle(context)->find_music_section(music, std::string_view(name, name_length));
    if (!section) {
        return to_result(section.error());
    }
    *out_section = *section;
    return RKAU_OK;
}

extern "C" rkau_result rkau_music_play(rkau_context* context, rkau_music_id music,
                                       rkau_music_section_id section) {
    if (context == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> played = from_handle(context)->play_music(music, section);
    return played ? RKAU_OK : to_result(played.error());
}

extern "C" rkau_result rkau_music_stop(rkau_context* context, float fade_seconds) {
    if (context == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> stopped = from_handle(context)->stop_music(fade_seconds);
    return stopped ? RKAU_OK : to_result(stopped.error());
}

extern "C" rkau_result rkau_music_set_param(rkau_context* context, rkau_music_id music,
                                            rkau_param_id param, float value) {
    if (context == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> set =
        from_handle(context)->set_music_param(music, param, static_cast<double>(value));
    return set ? RKAU_OK : to_result(set.error());
}
