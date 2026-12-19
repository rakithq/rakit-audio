// Shared parts of the C API layer.
#pragma once

#include "core/context.hpp"
#include "core/error.hpp"
#include "core/instance_pool.hpp"
#include "rakit_audio.h"

#include <utility>

namespace rakit::audio::capi {

// rkau_context is an opaque name for the core Context.
inline rkau_context* to_handle(Context* context) noexcept {
    return reinterpret_cast<rkau_context*>(context);
}

inline Context* from_handle(rkau_context* context) noexcept {
    return reinterpret_cast<Context*>(context);
}

inline const Context* from_handle(const rkau_context* context) noexcept {
    return reinterpret_cast<const Context*>(context);
}

// The result code of the C API for an error of the core. The switch has no
// default, so that the compiler warns when an Error value has no case.
inline rkau_result to_result(Error error) noexcept {
    switch (error) {
    case Error::invalid_argument:
        return RKAU_ERROR_INVALID_ARGUMENT;
    case Error::invalid_struct_size:
        return RKAU_ERROR_INVALID_STRUCT_SIZE;
    case Error::version_mismatch:
        return RKAU_ERROR_VERSION_MISMATCH;
    case Error::out_of_memory:
        return RKAU_ERROR_OUT_OF_MEMORY;
    case Error::file_write:
        return RKAU_ERROR_FILE_WRITE;
    case Error::file_read:
        return RKAU_ERROR_FILE_READ;
    case Error::invalid_file:
        return RKAU_ERROR_INVALID_FILE;
    case Error::not_found:
        return RKAU_ERROR_NOT_FOUND;
    case Error::pool_full:
        return RKAU_ERROR_POOL_FULL;
    case Error::stale_handle:
        return RKAU_ERROR_STALE_HANDLE;
    case Error::instance_limit:
        return RKAU_ERROR_INSTANCE_LIMIT;
    }
    std::unreachable();
}

// The C value of an instance state.
inline rkau_instance_state to_state(InstanceState state) noexcept {
    switch (state) {
    case InstanceState::ended:
        break;
    case InstanceState::is_virtual:
        return RKAU_INSTANCE_STATE_VIRTUAL;
    case InstanceState::playing:
        return RKAU_INSTANCE_STATE_PLAYING;
    case InstanceState::stopping:
        return RKAU_INSTANCE_STATE_STOPPING;
    }
    return RKAU_INSTANCE_STATE_ENDED;
}

} // namespace rakit::audio::capi
