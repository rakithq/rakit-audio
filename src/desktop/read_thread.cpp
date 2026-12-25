#include "desktop/read_thread.hpp"

#include "desktop/native_path.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <expected>
#include <mutex>

namespace rakit::audio::desktop {

std::expected<void, FileError> ReadThread::start() noexcept {
    {
        const std::scoped_lock lock(mutex_);
        running_ = true;
    }
    const std::expected<void, FileError> started = thread_.start(&ReadThread::run, this);
    if (!started) {
        const std::scoped_lock lock(mutex_);
        running_ = false;
    }
    return started;
}

std::expected<void, ReadThread::Refusal> ReadThread::take(const StreamRead& read) noexcept {
    {
        const std::scoped_lock lock(mutex_);
        if (!running_) {
            return std::unexpected(Refusal::stopped);
        }
        if (count_ == queue_size) {
            return std::unexpected(Refusal::queue_full);
        }
        queue_.at((first_ + count_) % queue_size) = read;
        ++count_;
    }
    wake_.notify_one();
    return {};
}

void ReadThread::stop() noexcept {
    {
        const std::scoped_lock lock(mutex_);
        running_ = false;
    }
    wake_.notify_one();
    thread_.join();
    // The thread is gone, and take() takes no more reads: the reads that wait
    // are the last ones.
    while (true) {
        std::unique_lock lock(mutex_);
        if (count_ == 0) {
            return;
        }
        const StreamRead read = pop();
        lock.unlock();
        complete_(read.request, RKAU_ERROR_FILE_READ, 0);
    }
}

bool ReadThread::stopped() const noexcept {
    const std::scoped_lock lock(mutex_);
    return !running_;
}

void ReadThread::run(void* self) noexcept {
    static_cast<ReadThread*>(self)->work();
}

void ReadThread::work() noexcept {
    while (true) {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [this] noexcept { return count_ > 0 || !running_; });
        if (!running_) {
            return;
        }
        const StreamRead read = pop();
        lock.unlock();
        const std::size_t size = read_(read);
        // The context can close the file or use the request again as soon as
        // the read is complete, so nothing here uses them after this call. The
        // thread has no lock here: take() must not wait for the disk.
        complete_(read.request, size == read.size ? RKAU_OK : RKAU_ERROR_FILE_READ, size);
    }
}

StreamRead ReadThread::pop() noexcept {
    const StreamRead read = queue_.at(first_);
    first_ = (first_ + 1) % queue_size;
    --count_;
    return read;
}

} // namespace rakit::audio::desktop
