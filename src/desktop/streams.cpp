#include "desktop/files.hpp"
#include "desktop/native_path.hpp"
#include "desktop/read_thread.hpp"
#include "desktop/stream_file.hpp"
#include "rakit_audio.h"
#include "rakit_audio_desktop.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <new>
#include <string_view>

using rakit::audio::desktop::FileError;
using rakit::audio::desktop::ReadThread;
using rakit::audio::desktop::StreamFile;
using rakit::audio::desktop::StreamRead;

namespace {

// The two functions of the read thread.
std::size_t read_file(const StreamRead& read) noexcept {
    return static_cast<const StreamFile*>(read.stream)->read(read.offset, read.buffer, read.size);
}

void complete_read(rkau_stream_request* request, rkau_result result, std::size_t size) noexcept {
    // It fails only for a request that is not pending, and the thread
    // completes each request once.
    rkau_stream_read_complete(request, result, size);
}

} // namespace

struct rkau_desktop_streams {
    explicit rkau_desktop_streams(const rkau_desktop_files* root) noexcept
        : files(root), thread(&read_file, &complete_read) {}

    const rkau_desktop_files* files;
    ReadThread thread;
};

namespace {

rkau_result to_result(FileError error) noexcept {
    switch (error) {
    case FileError::out_of_memory:
        return RKAU_ERROR_OUT_OF_MEMORY;
    case FileError::invalid_path:
    case FileError::read_failed:
        return RKAU_ERROR_FILE_READ;
    }
    return RKAU_ERROR_FILE_READ;
}

// NOLINTNEXTLINE(misc-const-correctness): the type must be the type of rkau_stream_interface.open.
rkau_result open(void* user_data, const char* path, std::size_t path_length, void** out_stream,
                 std::uint64_t* out_size) noexcept {
    if (out_stream != nullptr) {
        *out_stream = nullptr;
    }
    if (out_size != nullptr) {
        *out_size = 0;
    }
    if (path == nullptr || out_stream == nullptr || out_size == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const auto& streams = *static_cast<const rkau_desktop_streams*>(user_data);
    if (streams.thread.stopped()) {
        return RKAU_ERROR_FILE_READ;
    }
    const std::expected<StreamFile*, FileError> file = rakit::audio::desktop::open_desktop_file(
        streams.files, std::string_view(path, path_length));
    if (!file) {
        return to_result(file.error());
    }
    *out_stream = *file;
    *out_size = (*file)->size();
    return RKAU_OK;
}

rkau_result read(void* user_data, void* stream, std::uint64_t offset, void* buffer,
                 std::size_t size, rkau_stream_request* request) noexcept {
    if (stream == nullptr || buffer == nullptr || request == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    auto& streams = *static_cast<rkau_desktop_streams*>(user_data);
    const std::expected<void, ReadThread::Refusal> taken = streams.thread.take(StreamRead{
        .stream = stream,
        .offset = offset,
        .buffer = buffer,
        .size = size,
        .request = request,
    });
    if (!taken) {
        switch (taken.error()) {
        case ReadThread::Refusal::queue_full:
            return RKAU_ERROR_POOL_FULL;
        case ReadThread::Refusal::stopped:
            return RKAU_ERROR_FILE_READ;
        }
    }
    return RKAU_OK;
}

void close(void* /*user_data*/, void* stream) noexcept {
    delete static_cast<StreamFile*>(stream);
}

} // namespace

// NOLINTNEXTLINE(misc-const-correctness): the public header gives the type of the handle.
extern "C" rkau_result rkau_desktop_streams_create(rkau_desktop_files* files,
                                                   rkau_desktop_streams** out_streams) {
    if (out_streams == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_streams = nullptr;
    if (files == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    auto* streams = new (std::nothrow) rkau_desktop_streams(files);
    if (streams == nullptr) {
        return RKAU_ERROR_OUT_OF_MEMORY;
    }
    if (const std::expected<void, FileError> started = streams->thread.start(); !started) {
        delete streams;
        return to_result(started.error());
    }
    *out_streams = streams;
    return RKAU_OK;
}

extern "C" rkau_result rkau_desktop_streams_get_interface(rkau_desktop_streams* streams,
                                                          rkau_stream_interface* out_interface) {
    if (out_interface == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_interface = rkau_stream_interface{};
    if (streams == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_interface =
        rkau_stream_interface{.user_data = streams, .open = &open, .read = &read, .close = &close};
    return RKAU_OK;
}

extern "C" rkau_result rkau_desktop_streams_stop(rkau_desktop_streams* streams) {
    if (streams != nullptr) {
        streams->thread.stop();
    }
    return RKAU_OK;
}

// NOLINTNEXTLINE(misc-const-correctness): the public header gives the type of the handle.
extern "C" rkau_result rkau_desktop_streams_destroy(rkau_desktop_streams* streams) {
    // The end of the read thread object stops the thread.
    delete streams;
    return RKAU_OK;
}
