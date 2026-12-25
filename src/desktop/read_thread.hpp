// The read thread of the desktop streams: a queue of reads with a fixed size,
// and one thread that does them in the order of the requests
// (docs/adr/0029-desktop-streams-with-one-read-thread.md).
#pragma once

#include "desktop/native_path.hpp"
#include "desktop/thread.hpp"
#include "rakit_audio.h"

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>

namespace rakit::audio::desktop {

// One read that a context asked for (rkau_stream_interface.read).
struct StreamRead {
    void* stream = nullptr;
    std::uint64_t offset = 0;
    void* buffer = nullptr;
    std::size_t size = 0;
    rkau_stream_request* request = nullptr;
};

class ReadThread {
  public:
    // Does the read, and gives the bytes that it read. Less than the size of
    // the read is a failure.
    using ReadFunction = std::size_t (*)(const StreamRead& read) noexcept;
    // Tells the context that a read is complete (rkau_stream_read_complete).
    using CompleteFunction = void (*)(rkau_stream_request* request, rkau_result result,
                                      std::size_t size) noexcept;

    // Why take() did not take a read.
    enum class Refusal : std::uint8_t {
        // Too many reads wait. Ask again later.
        queue_full,
        // The thread does not run.
        stopped,
    };

    // The most reads that wait. A stream has at most one read for each block
    // of its ring and one for the end of its file: with the default settings,
    // 16 streams * (4 blocks ahead + 1 that plays + 1) = 96 reads. So all reads
    // of two such contexts fit. A full queue loses nothing: the context asks
    // again at its next update.
    static constexpr std::size_t queue_size = 256;

    ReadThread(ReadFunction read, CompleteFunction complete) noexcept
        : read_(read), complete_(complete) {}
    ~ReadThread() { stop(); }
    ReadThread(const ReadThread&) = delete;
    ReadThread& operator=(const ReadThread&) = delete;
    ReadThread(ReadThread&&) = delete;
    ReadThread& operator=(ReadThread&&) = delete;

    // Starts the thread. Call it once, before the first read. Fails with
    // FileError::out_of_memory when the system cannot start a thread.
    [[nodiscard]] std::expected<void, FileError> start() noexcept;

    // Puts a read at the end of the queue. The reader completes each read that
    // it took once, and does not use the stream, the buffer or the request
    // after that.
    [[nodiscard]] std::expected<void, Refusal> take(const StreamRead& read) noexcept;

    // Waits for the read that runs, ends the thread, and completes the reads
    // that wait as failed. The reader takes no read after that. A second stop
    // does nothing.
    void stop() noexcept;

    // True before start() and from the start of stop() on.
    [[nodiscard]] bool stopped() const noexcept;

  private:
    // The function of the thread.
    static void run(void* self) noexcept;
    void work() noexcept;
    // Takes the oldest read out of the queue. The caller has the lock, and the
    // queue is not empty.
    [[nodiscard]] StreamRead pop() noexcept;

    ReadFunction read_;
    CompleteFunction complete_;
    Thread thread_;
    // The lock guards all members below.
    mutable std::mutex mutex_;
    // Tells the thread about a new read or a stop.
    std::condition_variable wake_;
    bool running_ = false;
    // A ring: the oldest read is at first_.
    std::array<StreamRead, queue_size> queue_{};
    std::size_t first_ = 0;
    std::size_t count_ = 0;
};

} // namespace rakit::audio::desktop
