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

extern "C" rkau_result rkau_param_find(rkau_context* context, const char* name,
                                       std::size_t name_length, rkau_param_id* out_param) {
    if (out_param == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_param = 0;
    if (context == nullptr || (name == nullptr && name_length > 0)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<std::uint32_t, Error> param =
        from_handle(context)->find_param(std::string_view(name, name_length));
    if (!param) {
        return to_result(param.error());
    }
    *out_param = *param;
    return RKAU_OK;
}

extern "C" rkau_result rkau_param_find_value(rkau_context* context, rkau_param_id param,
                                             const char* name, std::size_t name_length,
                                             std::uint32_t* out_value) {
    if (out_value == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_value = 0;
    if (context == nullptr || (name == nullptr && name_length > 0)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<std::uint32_t, Error> value =
        from_handle(context)->find_param_value(param, std::string_view(name, name_length));
    if (!value) {
        return to_result(value.error());
    }
    *out_value = *value;
    return RKAU_OK;
}

extern "C" rkau_result rkau_event_set_param(rkau_context* context, rkau_event_id event,
                                            rkau_param_id param, float value) {
    if (context == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> set =
        from_handle(context)->set_event_param(event, param, static_cast<double>(value));
    return set ? RKAU_OK : to_result(set.error());
}

extern "C" rkau_result rkau_instance_set_param(rkau_context* context, rkau_instance instance,
                                               rkau_param_id param, float value) {
    if (context == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> set =
        from_handle(context)->set_instance_param(instance, param, static_cast<double>(value));
    return set ? RKAU_OK : to_result(set.error());
}
