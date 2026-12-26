// Headless test host: the host side of the C API, for tests.
//
// It gives a context description with a counting allocator, files from
// memory and a diagnostics recorder, for a stereo output at 48,000 frames
// per second.
#pragma once

#include "rakit_audio.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace rakit::test {

// The sample rate of the description from TestHost.
constexpr std::uint32_t default_sample_rate = 48000;

// The value of each byte of a new block from CountingAllocator.
constexpr unsigned char uninitialized_byte = 0xA5;

// A host allocator that counts allocations and checks each deallocation.
class CountingAllocator {
  public:
    CountingAllocator() noexcept = default;
    CountingAllocator(const CountingAllocator&) = delete;
    CountingAllocator& operator=(const CountingAllocator&) = delete;
    CountingAllocator(CountingAllocator&&) = delete;
    CountingAllocator& operator=(CountingAllocator&&) = delete;
    ~CountingAllocator();

    // The C API view of this allocator.
    rkau_allocator interface() noexcept;

    // Allocations that are not released yet.
    [[nodiscard]] std::size_t live_allocations() const noexcept { return live_allocations_; }
    // Allocations with `tag` that are not released yet.
    [[nodiscard]] std::size_t live_allocations(rkau_memory_tag tag) const noexcept;
    [[nodiscard]] std::size_t live_bytes() const noexcept { return live_bytes_; }
    // Bytes with `tag` that are not released yet.
    [[nodiscard]] std::size_t live_bytes(rkau_memory_tag tag) const noexcept;
    // The most bytes with `tag` that were live at one time.
    [[nodiscard]] std::size_t peak_bytes(rkau_memory_tag tag) const noexcept;
    // All allocations since this allocator was made.
    [[nodiscard]] std::size_t total_allocations() const noexcept { return total_allocations_; }
    // Deallocations that did not match an allocation (wrong size, alignment
    // or tag, or a block that this allocator did not give), and allocations
    // with an alignment that is not a power of two.
    [[nodiscard]] std::size_t errors() const noexcept { return errors_; }

    // After `count` more successful allocations, each allocation returns null.
    void fail_after(std::size_t count) noexcept;
    // When true, a block for an alignment below 8 has only that alignment:
    // for alignment 1, an odd address. By default, each block has an
    // alignment of 8 or more.
    void exact_alignment(bool exact) noexcept { exact_alignment_ = exact; }
    // When true, each block starts one byte after an address with the
    // alignment: a host allocator that breaks its contract.
    void misalign(bool misaligned) noexcept { misaligned_ = misaligned; }

  private:
    static void* allocate(void* user_data, std::size_t size, std::size_t alignment,
                          rkau_memory_tag tag) noexcept;
    static void deallocate(void* user_data, void* memory, std::size_t size, std::size_t alignment,
                           rkau_memory_tag tag) noexcept;

    std::size_t live_allocations_ = 0;
    bool exact_alignment_ = false;
    bool misaligned_ = false;
    // Made with its full size here, so that the allocator itself never calls
    // the global operator new. A tag outside it counts as an error.
    std::vector<std::size_t> live_allocations_by_tag_ = std::vector<std::size_t>(16);
    std::vector<std::size_t> live_bytes_by_tag_ = std::vector<std::size_t>(16);
    std::vector<std::size_t> peak_bytes_by_tag_ = std::vector<std::size_t>(16);
    std::size_t live_bytes_ = 0;
    std::size_t total_allocations_ = 0;
    std::size_t errors_ = 0;
    bool fail_enabled_ = false;
    std::size_t allocations_before_failure_ = 0;
};

// A file interface with files from memory. It counts the files that the
// library loaded and did not release yet.
class MemoryFiles {
  public:
    // Adds or replaces the file at `path`. The library keeps the bytes of
    // the old file until it releases them.
    void add(std::string path, std::string text);
    // Writes zeros over `size` bytes from `offset` of the file at `path`, in
    // the memory that the library reads: a test sees if it reads them again.
    void damage(std::string_view path, std::size_t offset, std::size_t size);
    // Removes the file at `path`, so that a load of it fails.
    void remove(std::string_view path);

    // The C API view of these files.
    rkau_file_interface interface() noexcept;

    // Files that the library loaded and did not release.
    [[nodiscard]] std::size_t live_files() const noexcept { return live_files_; }
    // Releases that did not match a load (wrong data or size).
    [[nodiscard]] std::size_t errors() const noexcept { return errors_; }
    // The loads of the file at `path` so far, also the ones that failed
    // because the file is missing.
    [[nodiscard]] std::size_t loads(std::string_view path) const;

  private:
    static rkau_result load(void* user_data, const char* path, std::size_t path_length,
                            const void** out_data, std::size_t* out_size) noexcept;
    static void release(void* user_data, const void* data, std::size_t size) noexcept;

    std::map<std::string, std::shared_ptr<std::string>, std::less<>> files_;
    std::map<std::string, std::size_t, std::less<>> loads_;
    // The file of each load that has no release yet, by its data, so that the
    // check of a release needs no scan of all files.
    std::multimap<const void*, std::shared_ptr<std::string>> live_loads_;
    std::size_t live_files_ = 0;
    std::size_t errors_ = 0;
};

// A stream interface with files from memory. A read completes inside the
// read call (synchronous), when the test calls complete_reads() (deferred),
// or on a worker thread of its own (threaded), as the host chooses.
class MemoryStreams {
  public:
    enum class Mode : std::uint8_t { synchronous, deferred, threaded };

    MemoryStreams() = default;
    MemoryStreams(const MemoryStreams&) = delete;
    MemoryStreams& operator=(const MemoryStreams&) = delete;
    MemoryStreams(MemoryStreams&&) = delete;
    MemoryStreams& operator=(MemoryStreams&&) = delete;
    // Stops the worker thread. The context must be destroyed first.
    ~MemoryStreams();

    // Adds or replaces the file at `path`. A stream that is open reads the
    // old file until its close.
    void add(std::string path, std::string bytes);
    // Removes the file at `path`, so that an open of it fails.
    void remove(std::string_view path);
    // Sets the mode. The threaded mode starts the worker thread.
    void set_mode(Mode mode);
    // While true, the worker thread completes no read: a late disk.
    void hold(bool held);
    // When true, each later read completes with a failure.
    void fail_reads(bool failed);
    // When true, each read call returns an error and takes no read.
    void refuse_reads(bool refused);
    // When true, each later read completes with one byte less than asked.
    void short_reads(bool short_read);

    // The C API view of these streams.
    rkau_stream_interface interface() noexcept;

    // Deferred mode: completes up to `count` reads that wait, oldest first,
    // and gives how many it completed.
    std::size_t complete_reads(std::size_t count = SIZE_MAX);
    // Reads that the host took and did not complete yet.
    [[nodiscard]] std::size_t pending_reads() const;
    // All reads that the host took.
    [[nodiscard]] std::size_t total_reads() const;
    // The bytes of each read that the host took after record_reads(), in the
    // order of the calls.
    void record_reads();
    struct ByteRange {
        std::uint64_t offset = 0;
        std::size_t size = 0;
    };
    [[nodiscard]] std::vector<ByteRange> read_ranges() const;
    // Streams that are open now, and all opens so far (also the failed
    // ones).
    [[nodiscard]] std::size_t open_streams() const;
    [[nodiscard]] std::size_t opens() const;
    // Calls that did not fit the contract: a close of a stream that is not
    // open or that has a read that is not complete, a read past the end of
    // the file, and a completion that the library did not take.
    [[nodiscard]] std::size_t errors() const;

  private:
    struct Read {
        std::shared_ptr<const std::string> file;
        std::uint64_t offset;
        void* buffer;
        std::size_t size;
        rkau_stream_request* request;
        // The open stream that the read is for.
        std::size_t stream;
    };

    static rkau_result open(void* user_data, const char* path, std::size_t path_length,
                            void** out_stream, std::uint64_t* out_size) noexcept;
    static rkau_result read(void* user_data, void* stream, std::uint64_t offset, void* buffer,
                            std::size_t size, rkau_stream_request* request) noexcept;
    static void close(void* user_data, void* stream) noexcept;
    // Copies the bytes and completes the read. Call it without the lock.
    void finish(const Read& read, bool failed);
    void work();

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::map<std::string, std::shared_ptr<const std::string>, std::less<>> files_;
    // The file of each open stream, by the number that the stream value
    // holds; null when it is closed.
    std::vector<std::shared_ptr<const std::string>> streams_;
    std::vector<std::size_t> stream_reads_;
    std::deque<Read> pending_;
    std::size_t in_progress_ = 0;
    Mode mode_ = Mode::synchronous;
    bool held_ = false;
    bool failed_ = false;
    bool refused_ = false;
    bool short_ = false;
    bool stopping_ = false;
    std::size_t total_reads_ = 0;
    bool records_ = false;
    std::vector<ByteRange> read_ranges_;
    std::size_t open_count_ = 0;
    std::size_t opens_ = 0;
    std::size_t errors_ = 0;
    std::thread worker_;
};

// Records each diagnostic as one line of text:
// "<severity> <file>:<line>:<column> <message>".
class DiagnosticsRecorder {
  public:
    // The C API view of this recorder.
    rkau_diagnostic_callback interface() noexcept;

    // All lines so far, each with a new line at its end.
    [[nodiscard]] std::string text() const;

  private:
    static void report(void* user_data, const rkau_diagnostic* diagnostic) noexcept;

    std::vector<std::string> lines_;
};

// A host for tests: owns the host side objects that a context uses.
class TestHost {
  public:
    CountingAllocator allocator;
    MemoryFiles files;
    DiagnosticsRecorder diagnostics;
    MemoryStreams streams;

    // A valid context description that uses the objects of this host.
    rkau_context_desc context_desc() noexcept;
};

// A context of a test host, destroyed at the end of the test.
class TestContext {
  public:
    explicit TestContext(TestHost& host) noexcept {
        const rkau_context_desc desc = host.context_desc();
        result_ = rkau_context_create(&desc, &context_);
    }
    // A context from `desc`, for a test that changes the description of a
    // host.
    explicit TestContext(const rkau_context_desc& desc) noexcept
        : result_(rkau_context_create(&desc, &context_)) {}
    ~TestContext() { rkau_context_destroy(context_); }
    TestContext(const TestContext&) = delete;
    TestContext& operator=(const TestContext&) = delete;
    TestContext(TestContext&&) = delete;
    TestContext& operator=(TestContext&&) = delete;

    [[nodiscard]] bool ok() const noexcept { return result_ == RKAU_OK && context_ != nullptr; }
    [[nodiscard]] rkau_context* get() const noexcept { return context_; }

  private:
    rkau_context* context_ = nullptr;
    rkau_result result_ = RKAU_ERROR_INVALID_ARGUMENT;
};

} // namespace rakit::test
