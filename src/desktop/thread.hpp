// One thread of the operating system. std::thread throws when the system
// cannot start a thread, which stops a program with no exceptions, so this
// class tells the failure instead.
#pragma once

#include "desktop/native_path.hpp"

#include <expected>

#ifndef _WIN32
// NOLINTNEXTLINE(misc-include-cleaner): it gives pthread_t, but from a private header.
#include <pthread.h>
#endif

namespace rakit::audio::desktop {

class Thread {
  public:
    using Function = void (*)(void* user_data) noexcept;

    Thread() noexcept = default;
    // The owner joins the thread first.
    ~Thread() = default;
    // The thread that runs keeps the address of this object.
    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;
    Thread(Thread&&) = delete;
    Thread& operator=(Thread&&) = delete;

    // Runs `function` on a new thread. Fails with FileError::out_of_memory
    // when the operating system has no room for one more thread. Call it only
    // when no thread runs.
    [[nodiscard]] std::expected<void, FileError> start(Function function, void* user_data) noexcept;

    // Waits until `function` returned. Does nothing when no thread started, or
    // after an earlier join.
    void join() noexcept;

  private:
    // The first function of the new thread: calls function_.
#ifdef _WIN32
    static unsigned __stdcall run(void* self) noexcept;
#else
    static void* run(void* self) noexcept;
#endif

    Function function_ = nullptr;
    void* user_data_ = nullptr;
    bool started_ = false;
#ifdef _WIN32
    void* handle_ = nullptr;
#else
    // NOLINTNEXTLINE(misc-include-cleaner): pthread.h gives it, but from a private header.
    pthread_t handle_{};
#endif
};

} // namespace rakit::audio::desktop
