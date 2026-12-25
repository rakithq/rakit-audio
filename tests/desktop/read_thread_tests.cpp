// Tests of the queue and the thread of the desktop streams, with a disk that
// the test controls. The tests wait for events, never for a time.
#include "desktop/read_thread.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

using rakit::audio::desktop::ReadThread;
using rakit::audio::desktop::StreamRead;

namespace {

// A disk that does a read only when the test allows it. It writes down each
// read that started and each completion.
class FakeDisk {
  public:
    // A request of the fake disk: the reader gives it back at the completion.
    struct Request {
        FakeDisk* disk = nullptr;
        int number = 0;
    };
    struct Completion {
        int number = 0;
        rkau_result result = RKAU_OK;
        std::size_t size = 0;

        bool operator==(const Completion&) const = default;
    };

    // The read `number`: its offset is the number too. It reads `size` bytes.
    StreamRead read(int number, std::size_t size = 8) {
        requests_.push_back(Request{.disk = this, .number = number});
        return StreamRead{
            .stream = this,
            .offset = static_cast<std::uint64_t>(number),
            .buffer = nullptr,
            .size = size,
            .request = reinterpret_cast<rkau_stream_request*>(&requests_.back()),
        };
    }

    // Lets `count` more reads go on.
    void allow(std::size_t count) {
        const std::scoped_lock lock(mutex_);
        allowed_ += count;
        changed_.notify_all();
    }
    // The read `number` gives `size` bytes, whatever its own size is.
    void give(int number, std::size_t size) {
        const std::scoped_lock lock(mutex_);
        short_read_ = number;
        short_size_ = size;
    }

    // Wait until `count` reads started or completed. They give false when that
    // takes longer than any machine needs.
    bool wait_for_started(std::size_t count) {
        return wait([this, count] { return started_.size() >= count; });
    }
    bool wait_for_completed(std::size_t count) {
        return wait([this, count] { return completed_.size() >= count; });
    }

    [[nodiscard]] std::vector<int> started() const {
        const std::scoped_lock lock(mutex_);
        return started_;
    }
    [[nodiscard]] std::vector<Completion> completed() const {
        const std::scoped_lock lock(mutex_);
        return completed_;
    }

    static std::size_t do_read(const StreamRead& read) noexcept {
        auto& disk = *static_cast<FakeDisk*>(read.stream);
        std::unique_lock lock(disk.mutex_);
        const auto number = static_cast<int>(read.offset);
        disk.started_.push_back(number);
        disk.changed_.notify_all();
        // With a limit, so that a test that fails can still end.
        disk.changed_.wait_for(lock, std::chrono::seconds(30),
                               [&disk] { return disk.allowed_ > 0; });
        disk.allowed_ -= disk.allowed_ > 0 ? 1U : 0U;
        return number == disk.short_read_ ? disk.short_size_ : read.size;
    }
    static void complete(rkau_stream_request* request, rkau_result result,
                         std::size_t size) noexcept {
        const auto& own = *reinterpret_cast<const Request*>(request);
        FakeDisk& disk = *own.disk;
        const std::scoped_lock lock(disk.mutex_);
        disk.completed_.push_back({.number = own.number, .result = result, .size = size});
        disk.changed_.notify_all();
    }

  private:
    template <class Condition> bool wait(Condition condition) {
        std::unique_lock lock(mutex_);
        return changed_.wait_for(lock, std::chrono::seconds(30), condition);
    }

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    // A deque: a request keeps its address when more come.
    std::deque<Request> requests_;
    std::vector<int> started_;
    std::vector<Completion> completed_;
    std::size_t allowed_ = 0;
    int short_read_ = -1;
    std::size_t short_size_ = 0;
};

// The numbers from `first` to before `end`.
std::vector<int> numbers(int first, int end) {
    std::vector<int> list;
    for (int number = first; number < end; ++number) {
        list.push_back(number);
    }
    return list;
}

std::vector<int> numbers_of(const std::vector<FakeDisk::Completion>& completions) {
    std::vector<int> list;
    list.reserve(completions.size());
    for (const FakeDisk::Completion& completion : completions) {
        list.push_back(completion.number);
    }
    return list;
}

} // namespace

TEST_CASE("the read thread does the reads of all streams in the order of the requests") {
    FakeDisk disk;
    ReadThread reader(&FakeDisk::do_read, &FakeDisk::complete);
    REQUIRE(reader.start().has_value());
    CHECK(!reader.stopped());
    // More reads than the queue holds, so that the ring goes around.
    constexpr int count = static_cast<int>(ReadThread::queue_size) * 3;
    disk.allow(count);
    for (int number = 0; number < count; ++number) {
        // The next read goes in when there is room for it.
        REQUIRE(disk.wait_for_completed(number < 100 ? 0 : static_cast<std::size_t>(number) - 100));
        REQUIRE(reader.take(disk.read(number)).has_value());
    }
    REQUIRE(disk.wait_for_completed(count));
    CHECK(disk.started() == numbers(0, count));
    CHECK(numbers_of(disk.completed()) == numbers(0, count));
    const FakeDisk::Completion last{.number = count - 1, .result = RKAU_OK, .size = 8};
    CHECK(disk.completed().back() == last);
}

TEST_CASE("the read thread takes reads while a slow read runs") {
    FakeDisk disk;
    ReadThread reader(&FakeDisk::do_read, &FakeDisk::complete);
    REQUIRE(reader.start().has_value());
    REQUIRE(reader.take(disk.read(0)).has_value());
    REQUIRE(disk.wait_for_started(1));
    // take() returns while the thread waits for the disk.
    CHECK(reader.take(disk.read(1)).has_value());
    CHECK(reader.take(disk.read(2)).has_value());
    CHECK(disk.started() == numbers(0, 1));
    CHECK(disk.completed().empty());
    disk.allow(3);
    REQUIRE(disk.wait_for_completed(3));
    CHECK(numbers_of(disk.completed()) == numbers(0, 3));
}

TEST_CASE("the read thread completes a short read as failed and goes on") {
    FakeDisk disk;
    disk.give(1, 5);
    disk.allow(3);
    ReadThread reader(&FakeDisk::do_read, &FakeDisk::complete);
    REQUIRE(reader.start().has_value());
    for (int number = 0; number < 3; ++number) {
        REQUIRE(reader.take(disk.read(number)).has_value());
    }
    REQUIRE(disk.wait_for_completed(3));
    const std::vector<FakeDisk::Completion> wanted{
        {.number = 0, .result = RKAU_OK, .size = 8},
        {.number = 1, .result = RKAU_ERROR_FILE_READ, .size = 5},
        {.number = 2, .result = RKAU_OK, .size = 8},
    };
    CHECK(disk.completed() == wanted);
}

namespace {

// Gives the reads `first` to `last` to the read thread.
void take_all(ReadThread& reader, FakeDisk& disk, int first, int last) {
    for (int number = first; number <= last; ++number) {
        REQUIRE(reader.take(disk.read(number)).has_value());
    }
}

} // namespace

TEST_CASE("the read thread refuses a read when its queue is full, with no completion") {
    FakeDisk disk;
    ReadThread reader(&FakeDisk::do_read, &FakeDisk::complete);
    REQUIRE(reader.start().has_value());
    // The first read runs, so it is not in the queue any more.
    REQUIRE(reader.take(disk.read(0)).has_value());
    REQUIRE(disk.wait_for_started(1));
    constexpr int last = static_cast<int>(ReadThread::queue_size);
    take_all(reader, disk, 1, last);
    const auto refused = reader.take(disk.read(1000));
    REQUIRE(!refused.has_value());
    CHECK(refused.error() == ReadThread::Refusal::queue_full);
    CHECK(!reader.stopped());

    // One read later, there is room for one more.
    disk.allow(1);
    REQUIRE(disk.wait_for_started(2));
    REQUIRE(reader.take(disk.read(last + 1)).has_value());
    CHECK(!reader.take(disk.read(1000)).has_value());
    disk.allow(ReadThread::queue_size + 1);
    REQUIRE(disk.wait_for_completed(ReadThread::queue_size + 2));
    reader.stop();
    CHECK(numbers_of(disk.completed()) == numbers(0, last + 2));
}

TEST_CASE("a stop of the read thread waits for the read that runs and fails the ones that wait") {
    FakeDisk disk;
    ReadThread reader(&FakeDisk::do_read, &FakeDisk::complete);
    REQUIRE(reader.start().has_value());
    for (int number = 0; number < 4; ++number) {
        REQUIRE(reader.take(disk.read(number)).has_value());
    }
    REQUIRE(disk.wait_for_started(1));
    std::thread stopper([&reader] { reader.stop(); });
    while (!reader.stopped()) {
        std::this_thread::yield();
    }
    // The stop cannot end yet, because the read still runs.
    CHECK(disk.completed().empty());
    const auto refused = reader.take(disk.read(1000));
    CHECK(!refused.has_value());
    CHECK((!refused && refused.error() == ReadThread::Refusal::stopped));
    // Enough for all reads: a read after the stop would show in started().
    disk.allow(4);
    stopper.join();
    CHECK(disk.started() == numbers(0, 1));
    const std::vector<FakeDisk::Completion> wanted{
        {.number = 0, .result = RKAU_OK, .size = 8},
        {.number = 1, .result = RKAU_ERROR_FILE_READ, .size = 0},
        {.number = 2, .result = RKAU_ERROR_FILE_READ, .size = 0},
        {.number = 3, .result = RKAU_ERROR_FILE_READ, .size = 0},
    };
    CHECK(disk.completed() == wanted);

    // A second stop does nothing.
    reader.stop();
    CHECK(disk.completed() == wanted);
    CHECK(reader.stopped());
    CHECK(!reader.take(disk.read(1000)).has_value());
}

TEST_CASE("the end of a read thread stops its thread and completes all reads") {
    FakeDisk disk;
    disk.allow(100);
    {
        ReadThread reader(&FakeDisk::do_read, &FakeDisk::complete);
        REQUIRE(reader.start().has_value());
        for (int number = 0; number < 100; ++number) {
            REQUIRE(reader.take(disk.read(number)).has_value());
        }
    }
    // Each read is complete once, as done or as failed.
    CHECK(numbers_of(disk.completed()) == numbers(0, 100));
}

TEST_CASE("a read thread with no thread takes no read, and its stop does nothing") {
    FakeDisk disk;
    ReadThread reader(&FakeDisk::do_read, &FakeDisk::complete);
    CHECK(reader.stopped());
    const auto refused = reader.take(disk.read(0));
    REQUIRE(!refused.has_value());
    CHECK(refused.error() == ReadThread::Refusal::stopped);
    reader.stop();
    CHECK(disk.completed().empty());
}

namespace {

// A read whose memory goes away at its completion, and which then asks for
// the next read of its chain.
struct ChainedRead {
    ReadThread* reader = nullptr;
    int left = 0;
    std::mutex* mutex = nullptr;
    std::condition_variable* done = nullptr;
    int* completed = nullptr;
    std::array<char, 16> buffer{};

    static bool send(std::unique_ptr<ChainedRead> read) {
        const StreamRead request{
            .stream = read.get(),
            .offset = 0,
            .buffer = read->buffer.data(),
            .size = read->buffer.size(),
            .request = reinterpret_cast<rkau_stream_request*>(read.get()),
        };
        if (!read->reader->take(request)) {
            return false;
        }
        // The completion owns the read now.
        std::ignore = read.release();
        return true;
    }
    static std::size_t do_read(const StreamRead& read) noexcept {
        static_cast<ChainedRead*>(read.stream)->buffer.fill('x');
        return read.size;
    }
    static void complete(rkau_stream_request* request, rkau_result /*result*/,
                         std::size_t /*size*/) noexcept {
        std::unique_ptr<ChainedRead> self(reinterpret_cast<ChainedRead*>(request));
        const ChainedRead copy = *self;
        self.reset();
        if (copy.left > 0) {
            auto next = std::make_unique<ChainedRead>(copy);
            --next->left;
            send(std::move(next));
        }
        const std::scoped_lock lock(*copy.mutex);
        ++*copy.completed;
        copy.done->notify_all();
    }
};

} // namespace

TEST_CASE("a completion of the read thread can free the read and send the next one") {
    // The reader must have no lock during the completion, and must not use the
    // stream, the buffer or the request after it: the address sanitizer finds
    // a use of the freed memory.
    std::mutex mutex;
    std::condition_variable done;
    int completed = 0;
    ReadThread reader(&ChainedRead::do_read, &ChainedRead::complete);
    REQUIRE(reader.start().has_value());
    auto first = std::make_unique<ChainedRead>();
    first->reader = &reader;
    first->left = 9;
    first->mutex = &mutex;
    first->done = &done;
    first->completed = &completed;
    REQUIRE(ChainedRead::send(std::move(first)));
    std::unique_lock lock(mutex);
    CHECK(done.wait_for(lock, std::chrono::seconds(30), [&completed] { return completed == 10; }));
}
