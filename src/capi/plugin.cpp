#include "rakit_audio.h"

#include "capi/capi.hpp"
#include "core/error.hpp"

#include <expected>

using rakit::audio::Error;
using rakit::audio::capi::from_handle;
using rakit::audio::capi::to_result;

extern "C" rkau_result rkau_effect_register(rkau_context* context, const rkau_effect_desc* desc) {
    if (context == nullptr || desc == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    if (desc->struct_size != sizeof(rkau_effect_desc)) {
        return RKAU_ERROR_INVALID_STRUCT_SIZE;
    }
    const std::expected<void, Error> added = from_handle(context)->register_effect(*desc);
    return added ? RKAU_OK : to_result(added.error());
}

extern "C" rkau_result rkau_decoder_register(rkau_context* context, const rkau_decoder_desc* desc) {
    if (context == nullptr || desc == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    if (desc->struct_size != sizeof(rkau_decoder_desc)) {
        return RKAU_ERROR_INVALID_STRUCT_SIZE;
    }
    const std::expected<void, Error> added = from_handle(context)->register_decoder(*desc);
    return added ? RKAU_OK : to_result(added.error());
}
