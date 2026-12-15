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

extern "C" rkau_result rkau_mix_load(rkau_context* context, const char* path,
                                     std::size_t path_length) {
    if (context == nullptr || (path == nullptr && path_length > 0)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> loaded =
        from_handle(context)->load_mix(std::string_view(path, path_length));
    return loaded ? RKAU_OK : to_result(loaded.error());
}

extern "C" rkau_result rkau_bus_find(rkau_context* context, const char* name,
                                     std::size_t name_length, rkau_bus_id* out_bus) {
    if (out_bus == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_bus = 0;
    if (context == nullptr || (name == nullptr && name_length > 0)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<std::uint32_t, Error> bus =
        from_handle(context)->find_bus(std::string_view(name, name_length));
    if (!bus) {
        return to_result(bus.error());
    }
    *out_bus = *bus;
    return RKAU_OK;
}

extern "C" rkau_result rkau_bus_set_paused(rkau_context* context, rkau_bus_id bus,
                                           std::uint32_t paused) {
    if (context == nullptr || paused > 1) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> set = from_handle(context)->set_bus_paused(bus, paused == 1);
    return set ? RKAU_OK : to_result(set.error());
}
