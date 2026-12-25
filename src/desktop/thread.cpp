#include "desktop/thread.hpp"

#include "desktop/native_path.hpp"

#include <expected>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <process.h>

#include <cstdint>
#else
#include <pthread.h>
#endif

namespace rakit::audio::desktop {

#ifdef _WIN32
unsigned __stdcall Thread::run(void* self) noexcept {
    const auto& thread = *static_cast<const Thread*>(self);
    thread.function_(thread.user_data_);
    return 0;
}
#else
// NOLINTNEXTLINE(misc-const-correctness): the type must be the type that pthread_create takes.
void* Thread::run(void* self) noexcept {
    const auto& thread = *static_cast<const Thread*>(self);
    thread.function_(thread.user_data_);
    return nullptr;
}
#endif

std::expected<void, FileError> Thread::start(Function function, void* user_data) noexcept {
    function_ = function;
    user_data_ = user_data;
#ifdef _WIN32
    // Not CreateThread: the C library needs its own function to give its
    // memory for the thread back.
    const std::uintptr_t handle = _beginthreadex(nullptr, 0, &Thread::run, this, 0, nullptr);
    started_ = handle != 0;
    // NOLINTNEXTLINE(performance-no-int-to-ptr): _beginthreadex gives the handle as a number.
    handle_ = reinterpret_cast<void*>(handle);
#else
    started_ = pthread_create(&handle_, nullptr, &Thread::run, this) == 0;
#endif
    if (!started_) {
        return std::unexpected(FileError::out_of_memory);
    }
    return {};
}

void Thread::join() noexcept {
    if (!started_) {
        return;
    }
    started_ = false;
#ifdef _WIN32
    WaitForSingleObject(handle_, INFINITE);
    CloseHandle(handle_);
#else
    pthread_join(handle_, nullptr);
#endif
}

} // namespace rakit::audio::desktop
