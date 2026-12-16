#include "rakit_audio.h"

#include "capi/capi.hpp"
#include "core/error.hpp"

#include <cstddef>
#include <expected>
#include <string_view>

using rakit::audio::Error;
using rakit::audio::capi::from_handle;
using rakit::audio::capi::to_result;

extern "C" rkau_result rkau_file_changed(rkau_context* context, const char* path,
                                         std::size_t path_length) {
    if (context == nullptr || (path == nullptr && path_length > 0)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> reloaded =
        from_handle(context)->reload_file(std::string_view(path, path_length));
    return reloaded ? RKAU_OK : to_result(reloaded.error());
}
