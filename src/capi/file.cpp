#include "rakit_audio.h"

#include "capi/capi.hpp"
#include "core/context.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "data/sound_keys.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

namespace {

using rakit::audio::Error;
using rakit::audio::FilePlay;
using rakit::audio::capi::from_handle;
using rakit::audio::capi::read_desc;
using rakit::audio::capi::to_result;
using rakit::audio::data::LoadMode;

// The size of rkau_file_play_desc in the first version.
constexpr std::size_t desc_first_size = sizeof(rkau_file_play_desc);

std::optional<LoadMode> to_load_mode(rkau_load_mode mode) noexcept {
    switch (mode) {
    case RKAU_LOAD_MODE_STREAM:
        return LoadMode::stream;
    case RKAU_LOAD_MODE_COMPRESSED:
        return LoadMode::compressed;
    case RKAU_LOAD_MODE_DECODED:
        return LoadMode::decoded;
    default:
        return std::nullopt;
    }
}

// True for a time of 0 or more. NaN gives false.
bool is_time(double seconds) noexcept {
    return std::isfinite(seconds) && seconds >= 0.0;
}

// Checks a host description, and gives the play of the core.
std::expected<FilePlay, Error> to_play(const rkau_file_play_desc& from_host) noexcept {
    const std::expected<rkau_file_play_desc, Error> desc = read_desc(from_host, desc_first_size);
    if (!desc) {
        return std::unexpected(desc.error());
    }
    const std::optional<LoadMode> mode = to_load_mode(desc->load_mode);
    const auto volume_db = static_cast<double>(desc->volume_db);
    const bool volume_fits =
        volume_db >= rakit::audio::min_volume_db && volume_db <= rakit::audio::max_volume_db;
    if (!mode || desc->path == nullptr || desc->path_length == 0 || !volume_fits ||
        desc->loop > 1 || !is_time(static_cast<double>(desc->fade_in_seconds)) ||
        !is_time(desc->start_seconds)) {
        return std::unexpected(Error::invalid_argument);
    }
    return FilePlay{
        .path = std::string_view(desc->path, desc->path_length),
        .mode = *mode,
        .bus = desc->bus,
        .volume_db = volume_db,
        .loop = desc->loop == 1,
        .fade_in_seconds = static_cast<double>(desc->fade_in_seconds),
        .start_seconds = desc->start_seconds,
    };
}

} // namespace

extern "C" rkau_result rkau_file_play(rkau_context* context, const rkau_file_play_desc* desc,
                                      rkau_instance* out_instance) {
    if (out_instance != nullptr) {
        *out_instance = 0;
    }
    if (context == nullptr || desc == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<std::uint64_t, Error> instance =
        to_play(*desc).and_then([context](const FilePlay& play) noexcept {
            return from_handle(context)->play_file(play);
        });
    if (!instance) {
        return to_result(instance.error());
    }
    if (out_instance != nullptr) {
        *out_instance = *instance;
    }
    return RKAU_OK;
}
