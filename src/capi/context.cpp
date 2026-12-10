#include "rakit_audio.h"

#include "core/context.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "core/output_format.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <utility>

namespace {

using rakit::audio::Context;
using rakit::audio::ContextSettings;
using rakit::audio::Error;
using rakit::audio::HostAllocator;
using rakit::audio::is_supported_channel_count;
using rakit::audio::is_supported_sample_rate;

// rkau_context is an opaque name for the core Context.
rkau_context* to_handle(Context* context) noexcept {
    return reinterpret_cast<rkau_context*>(context);
}

Context* from_handle(rkau_context* context) noexcept {
    return reinterpret_cast<Context*>(context);
}

// The result code of the C API for an error of the core. The switch has no
// default, so that the compiler warns when an Error value has no case.
rkau_result to_result(Error error) noexcept {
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
    }
    std::unreachable();
}

// A host built with header version `host_version` can use this library when
// the major versions are equal and, before 1.0, the minor versions are equal
// too (docs/c-api-rules.md, rule 8).
bool is_compatible_version(std::uint32_t host_version) noexcept {
    static_assert(RKAU_VERSION_MAJOR == 0, "add the rule for version 1.0 and later");
    return RKAU_VERSION_GET_MAJOR(host_version) == RKAU_VERSION_MAJOR &&
           RKAU_VERSION_GET_MINOR(host_version) == RKAU_VERSION_MINOR;
}

// The size of rkau_context_desc in the first released version. Until the
// first release, it is the full size. The library accepts each size from this
// one to sizeof(rkau_context_desc).
constexpr std::size_t context_desc_first_size = sizeof(rkau_context_desc);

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

// Checks a host description and makes a context from it.
std::expected<Context*, Error> create_context(const rkau_context_desc* desc) noexcept {
    if (desc == nullptr) {
        return std::unexpected(Error::invalid_argument);
    }
    // struct_size and version come first in each version of the struct, so
    // read them before the size check: a newer host must get a version error.
    if (desc->struct_size < offsetof(rkau_context_desc, version) + sizeof(desc->version)) {
        return std::unexpected(Error::invalid_struct_size);
    }
    if (!is_compatible_version(desc->version)) {
        return std::unexpected(Error::version_mismatch);
    }
    const std::expected<rkau_context_desc, Error> settings =
        read_desc(*desc, context_desc_first_size);
    if (!settings) {
        return std::unexpected(settings.error());
    }
    if (settings->allocator.allocate == nullptr || settings->allocator.deallocate == nullptr) {
        return std::unexpected(Error::invalid_argument);
    }
    // A file interface needs both functions, or none.
    if ((settings->files.load == nullptr) != (settings->files.release == nullptr)) {
        return std::unexpected(Error::invalid_argument);
    }
    if (!is_supported_sample_rate(settings->sample_rate) ||
        !is_supported_channel_count(settings->channel_count)) {
        return std::unexpected(Error::invalid_argument);
    }
    return Context::create(HostAllocator(settings->allocator),
                           ContextSettings{
                               .sample_rate = settings->sample_rate,
                               .channel_count = settings->channel_count,
                               .files = settings->files,
                               .diagnostics = settings->diagnostics,
                           });
}

} // namespace

extern "C" rkau_result rkau_context_create(const rkau_context_desc* desc,
                                           rkau_context** out_context) {
    if (out_context == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_context = nullptr;
    const std::expected<Context*, Error> context = create_context(desc);
    if (!context) {
        return to_result(context.error());
    }
    *out_context = to_handle(*context);
    return RKAU_OK;
}

extern "C" rkau_result rkau_context_destroy(rkau_context* context) {
    if (context == nullptr) {
        return RKAU_OK;
    }
    Context::destroy(from_handle(context));
    return RKAU_OK;
}

extern "C" rkau_result rkau_context_render(rkau_context* context, float* out_frames,
                                           std::uint32_t frame_count) {
    if (context == nullptr || (out_frames == nullptr && frame_count > 0)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    from_handle(context)->render(out_frames, frame_count);
    return RKAU_OK;
}
