// Shared parts of the C API layer.
#pragma once

#include "core/context.hpp"
#include "core/error.hpp"
#include "core/instance_pool.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <expected>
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

// Copies the fields of a host description that its struct_size covers into a
// description of the size that this library knows. Fields that the host does
// not know are zero.
template <class Desc>
std::expected<Desc, Error> read_desc(const Desc& from_host, std::size_t first_size) noexcept {
    if (from_host.struct_size < first_size || from_host.struct_size > sizeof(Desc)) {
        return std::unexpected(Error::invalid_struct_size);
    }
    Desc out{};
    std::memcpy(&out, &from_host, from_host.struct_size);
    return out;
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

} // namespace rakit::audio::capi
