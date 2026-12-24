#include "rakit_audio.h"

#include "capi/capi.hpp"
#include "core/beat_clock.hpp"
#include "core/error.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

using rakit::audio::Error;
using rakit::audio::HeardBeat;
using rakit::audio::capi::from_handle;
using rakit::audio::capi::to_result;
using rakit::audio::capi::write_output;

namespace {

// The size of rkau_music_beat in the first version.
constexpr std::size_t music_beat_first_size = sizeof(rkau_music_beat);

} // namespace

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

extern "C" rkau_result rkau_music_get_beat(const rkau_context* context, std::uint64_t time,
                                           rkau_music_beat* out_beat) {
    return write_output(out_beat, music_beat_first_size, [&](rkau_music_beat& beat) -> rkau_result {
        if (context == nullptr) {
            return RKAU_ERROR_INVALID_ARGUMENT;
        }
        const std::expected<HeardBeat, Error> heard = from_handle(context)->heard_beat(time);
        if (!heard) {
            return to_result(heard.error());
        }
        beat.is_playing = heard->plays ? 1U : 0U;
        beat.section = heard->section;
        beat.next_section = heard->next_section;
        beat.bar = heard->bar;
        beat.beat = heard->beat;
        beat.beats_per_bar = heard->beats_per_bar;
        beat.beat_fraction = static_cast<float>(heard->beat_fraction);
        beat.seconds_from_beat = heard->seconds_from_beat;
        beat.bpm = heard->bpm;
        return RKAU_OK;
    });
}
