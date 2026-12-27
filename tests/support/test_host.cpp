#include "test_host.hpp"

#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rakit::test {
namespace {

// Each block starts with a header, so that a deallocation can be checked
// with no other memory.
struct BlockHeader {
    std::uint64_t magic;
    void* base;
    std::size_t size;
    std::size_t alignment;
    rkau_memory_tag tag;
};

constexpr std::uint64_t live_magic = 0x52414b49544c4956U;  // "RAKITLIV"
constexpr std::uint64_t freed_magic = 0x52414b4954465245U; // "RAKITFRE"

bool is_power_of_two(std::size_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

// The header in front of a block. A block with exact alignment can start up
// to alignof(BlockHeader) - 1 bytes after the end of its header.
BlockHeader* header_of(const void* memory) noexcept {
    const std::uintptr_t start = reinterpret_cast<std::uintptr_t>(memory) - sizeof(BlockHeader);
    return reinterpret_cast<BlockHeader*>(start & ~(std::uintptr_t{alignof(BlockHeader)} - 1));
}

} // namespace

CountingAllocator::~CountingAllocator() {
    if (live_allocations_ != 0) {
        std::fprintf(stderr, "CountingAllocator: %zu allocations (%zu bytes) not released\n",
                     live_allocations_, live_bytes_);
    }
}

rkau_allocator CountingAllocator::interface() noexcept {
    return rkau_allocator{
        .user_data = this,
        .allocate = &CountingAllocator::allocate,
        .deallocate = &CountingAllocator::deallocate,
    };
}

std::size_t CountingAllocator::live_allocations(rkau_memory_tag tag) const noexcept {
    return tag < live_allocations_by_tag_.size() ? live_allocations_by_tag_[tag] : 0;
}

std::size_t CountingAllocator::live_bytes(rkau_memory_tag tag) const noexcept {
    return tag < live_bytes_by_tag_.size() ? live_bytes_by_tag_[tag] : 0;
}

std::size_t CountingAllocator::peak_bytes(rkau_memory_tag tag) const noexcept {
    return tag < peak_bytes_by_tag_.size() ? peak_bytes_by_tag_[tag] : 0;
}

void CountingAllocator::fail_after(std::size_t count) noexcept {
    fail_enabled_ = true;
    allocations_before_failure_ = count;
}

void* CountingAllocator::allocate(void* user_data, std::size_t size, std::size_t alignment,
                                  rkau_memory_tag tag) noexcept {
    auto* self = static_cast<CountingAllocator*>(user_data);
    if (!is_power_of_two(alignment) || tag >= self->live_allocations_by_tag_.size()) {
        ++self->errors_;
        return nullptr;
    }
    if (self->fail_enabled_) {
        if (self->allocations_before_failure_ == 0) {
            return nullptr;
        }
        --self->allocations_before_failure_;
    }
    // With exact alignment, a block for a small alignment is at an address
    // that has only that alignment, as a host allocator can give it.
    std::size_t offset = self->exact_alignment_ && alignment < alignof(BlockHeader) ? alignment : 0;
    if (self->misaligned_) {
        offset = 1;
    }
    alignment = std::max(alignment, alignof(BlockHeader));
    // Room for the header in front of the block, plus room to align.
    const std::size_t total = size + sizeof(BlockHeader) + alignment + offset;
    void* base = std::malloc(total);
    if (base == nullptr) {
        return nullptr;
    }
    const auto first = reinterpret_cast<std::uintptr_t>(base) + sizeof(BlockHeader);
    const std::uintptr_t aligned = (first + (alignment - 1)) & ~(std::uintptr_t{alignment} - 1);
    void* memory = reinterpret_cast<void*>(aligned + offset);
    *header_of(memory) = BlockHeader{
        .magic = live_magic,
        .base = base,
        .size = size,
        .alignment = alignment,
        .tag = tag,
    };

    // Fill the block with a pattern, so that a read of memory that the
    // library did not write gives a visible value and not zero.
    std::memset(memory, uninitialized_byte, size);
    ++self->live_allocations_;
    ++self->live_allocations_by_tag_[tag];
    self->live_bytes_ += size;
    self->live_bytes_by_tag_[tag] += size;
    self->peak_bytes_by_tag_[tag] =
        std::max(self->peak_bytes_by_tag_[tag], self->live_bytes_by_tag_[tag]);
    ++self->total_allocations_;
    return memory;
}

void CountingAllocator::deallocate(void* user_data, void* memory, std::size_t size,
                                   std::size_t alignment, rkau_memory_tag tag) noexcept {
    auto* self = static_cast<CountingAllocator*>(user_data);
    if (memory == nullptr) {
        ++self->errors_;
        return;
    }
    BlockHeader* header = header_of(memory);
    alignment = std::max(alignment, alignof(BlockHeader));
    if (header->magic != live_magic || header->size != size || header->alignment != alignment ||
        header->tag != tag) {
        ++self->errors_;
        return;
    }
    header->magic = freed_magic;
    --self->live_allocations_;
    --self->live_allocations_by_tag_[tag];
    self->live_bytes_ -= size;
    self->live_bytes_by_tag_[tag] -= size;
    std::free(header->base);
}

void MemoryFiles::add(std::string path, std::string text) {
    files_[std::move(path)] = std::make_shared<std::string>(std::move(text));
}

void MemoryFiles::damage(std::string_view path, std::size_t offset, std::size_t size) {
    if (const auto found = files_.find(path);
        found != files_.end() && offset + size <= found->second->size()) {
        std::fill_n(found->second->begin() + static_cast<std::ptrdiff_t>(offset), size, char{0});
    }
}

void MemoryFiles::remove(std::string_view path) {
    if (const auto found = files_.find(path); found != files_.end()) {
        files_.erase(found);
    }
}

rkau_file_interface MemoryFiles::interface() noexcept {
    return rkau_file_interface{
        .user_data = this,
        .load = &MemoryFiles::load,
        .release = &MemoryFiles::release,
    };
}

std::size_t MemoryFiles::loads(std::string_view path) const {
    const auto found = loads_.find(path);
    return found == loads_.end() ? 0 : found->second;
}

rkau_result MemoryFiles::load(void* user_data, const char* path, std::size_t path_length,
                              const void** out_data, std::size_t* out_size) noexcept {
    auto* self = static_cast<MemoryFiles*>(user_data);
    const std::string_view name(path, path_length);
    const auto file = self->files_.find(name);
    if (file == self->files_.end()) {
        ++self->loads_[std::string(name)];
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    *out_data = file->second->data();
    *out_size = file->second->size();
    ++self->live_files_;
    self->live_loads_.emplace(file->second->data(), file->second);
    ++self->loads_[file->first];
    return RKAU_OK;
}

void MemoryFiles::release(void* user_data, const void* data, std::size_t size) noexcept {
    auto* self = static_cast<MemoryFiles*>(user_data);
    for (auto [first, last] = self->live_loads_.equal_range(data); first != last; ++first) {
        if (first->second->size() == size) {
            self->live_loads_.erase(first);
            --self->live_files_;
            return;
        }
    }
    ++self->errors_;
}

MemoryStreams::~MemoryStreams() {
    {
        const std::scoped_lock lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void MemoryStreams::remove(std::string_view path) {
    const std::scoped_lock lock(mutex_);
    if (const auto found = files_.find(path); found != files_.end()) {
        files_.erase(found);
    }
}

void MemoryStreams::add(std::string path, std::string bytes) {
    const std::scoped_lock lock(mutex_);
    files_[std::move(path)] = std::make_shared<const std::string>(std::move(bytes));
}

void MemoryStreams::set_mode(Mode mode) {
    {
        const std::scoped_lock lock(mutex_);
        mode_ = mode;
    }
    if (mode == Mode::threaded && !worker_.joinable()) {
        worker_ = std::thread(&MemoryStreams::work, this);
    }
    wake_.notify_all();
}

void MemoryStreams::hold(bool held) {
    {
        const std::scoped_lock lock(mutex_);
        held_ = held;
    }
    wake_.notify_all();
}

void MemoryStreams::fail_reads(bool failed) {
    const std::scoped_lock lock(mutex_);
    failed_ = failed;
}

void MemoryStreams::refuse_reads(bool refused) {
    const std::scoped_lock lock(mutex_);
    refused_ = refused;
}

void MemoryStreams::short_reads(bool short_read) {
    const std::scoped_lock lock(mutex_);
    short_ = short_read;
}

rkau_stream_interface MemoryStreams::interface() noexcept {
    return rkau_stream_interface{
        .user_data = this,
        .open = &MemoryStreams::open,
        .read = &MemoryStreams::read,
        .close = &MemoryStreams::close,
    };
}

std::size_t MemoryStreams::complete_reads(std::size_t count) {
    std::size_t completed = 0;
    while (completed < count) {
        Read next{};
        bool failed = false;
        {
            const std::scoped_lock lock(mutex_);
            if (pending_.empty()) {
                break;
            }
            next = pending_.front();
            pending_.pop_front();
            ++in_progress_;
            failed = failed_;
        }
        finish(next, failed);
        ++completed;
    }
    return completed;
}

std::size_t MemoryStreams::pending_reads() const {
    const std::scoped_lock lock(mutex_);
    return pending_.size() + in_progress_;
}

std::size_t MemoryStreams::total_reads() const {
    const std::scoped_lock lock(mutex_);
    return total_reads_;
}

void MemoryStreams::record_reads() {
    const std::scoped_lock lock(mutex_);
    records_ = true;
}

std::vector<MemoryStreams::ByteRange> MemoryStreams::read_ranges() const {
    const std::scoped_lock lock(mutex_);
    return read_ranges_;
}

std::size_t MemoryStreams::open_streams() const {
    const std::scoped_lock lock(mutex_);
    return open_count_;
}

std::size_t MemoryStreams::opens() const {
    const std::scoped_lock lock(mutex_);
    return opens_;
}

std::size_t MemoryStreams::errors() const {
    const std::scoped_lock lock(mutex_);
    return errors_;
}

rkau_result MemoryStreams::open(void* user_data, const char* path, std::size_t path_length,
                                void** out_stream, std::uint64_t* out_size) noexcept {
    auto* self = static_cast<MemoryStreams*>(user_data);
    const std::scoped_lock lock(self->mutex_);
    ++self->opens_;
    const auto file = self->files_.find(std::string_view(path, path_length));
    if (file == self->files_.end()) {
        return RKAU_ERROR_FILE_READ;
    }
    self->streams_.push_back(file->second);
    self->stream_reads_.push_back(0);
    ++self->open_count_;
    // The stream value is its number plus 1, so that it is never null.
    *out_stream = reinterpret_cast<void*>(self->streams_.size());
    *out_size = file->second->size();
    return RKAU_OK;
}

rkau_result MemoryStreams::read(void* user_data, void* stream, std::uint64_t offset, void* buffer,
                                std::size_t size, rkau_stream_request* request) noexcept {
    auto* self = static_cast<MemoryStreams*>(user_data);
    Read next{};
    bool now = false;
    bool failed = false;
    {
        const std::scoped_lock lock(self->mutex_);
        const auto number = reinterpret_cast<std::uintptr_t>(stream);
        if (number == 0 || number > self->streams_.size() ||
            self->streams_[number - 1] == nullptr) {
            ++self->errors_;
            return RKAU_ERROR_INVALID_ARGUMENT;
        }
        if (self->refused_) {
            return RKAU_ERROR_FILE_READ;
        }
        const std::shared_ptr<const std::string>& file = self->streams_[number - 1];
        if (offset > file->size() || size > file->size() - offset) {
            ++self->errors_;
        }
        next = Read{
            .file = file,
            .offset = offset,
            .buffer = buffer,
            .size = size,
            .request = request,
            .stream = number - 1,
        };
        ++self->total_reads_;
        if (self->records_) {
            self->read_ranges_.push_back(ByteRange{.offset = offset, .size = size});
        }
        ++self->stream_reads_[number - 1];
        if (self->mode_ == Mode::synchronous) {
            now = true;
            failed = self->failed_;
            ++self->in_progress_;
        } else {
            self->pending_.push_back(next);
        }
    }
    if (now) {
        self->finish(next, failed);
    } else {
        self->wake_.notify_all();
    }
    return RKAU_OK;
}

void MemoryStreams::close(void* user_data, void* stream) noexcept {
    auto* self = static_cast<MemoryStreams*>(user_data);
    const std::scoped_lock lock(self->mutex_);
    const auto number = reinterpret_cast<std::uintptr_t>(stream);
    if (number == 0 || number > self->streams_.size() || self->streams_[number - 1] == nullptr ||
        self->stream_reads_[number - 1] != 0) {
        ++self->errors_;
        return;
    }
    self->streams_[number - 1] = nullptr;
    --self->open_count_;
}

void MemoryStreams::finish(const Read& read, bool failed) {
    std::size_t copied = 0;
    bool short_read = false;
    {
        const std::scoped_lock lock(mutex_);
        short_read = short_;
    }
    if (!failed && read.offset <= read.file->size()) {
        copied = std::min<std::size_t>(read.size, read.file->size() - read.offset);
        if (short_read && copied > 0) {
            --copied;
        }
        std::memcpy(read.buffer, read.file->data() + read.offset, copied);
    }
    // The count goes down first: the library can close the stream as soon
    // as it sees the read complete.
    {
        const std::scoped_lock lock(mutex_);
        --in_progress_;
        --stream_reads_[read.stream];
    }
    if (rkau_stream_read_complete(read.request, failed ? RKAU_ERROR_FILE_READ : RKAU_OK, copied) !=
        RKAU_OK) {
        const std::scoped_lock lock(mutex_);
        ++errors_;
    }
}

void MemoryStreams::work() {
    for (;;) {
        Read next{};
        bool failed = false;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] {
                return stopping_ || (!held_ && mode_ == Mode::threaded && !pending_.empty());
            });
            if (stopping_) {
                return;
            }
            next = pending_.front();
            pending_.pop_front();
            ++in_progress_;
            failed = failed_;
        }
        finish(next, failed);
    }
}

rkau_diagnostic_callback DiagnosticsRecorder::interface() noexcept {
    return rkau_diagnostic_callback{.user_data = this, .report = &DiagnosticsRecorder::report};
}

std::string DiagnosticsRecorder::text() const {
    std::string text;
    for (const std::string& line : lines_) {
        text += line;
        text += '\n';
    }
    return text;
}

void DiagnosticsRecorder::report(void* user_data, const rkau_diagnostic* diagnostic) noexcept {
    auto* self = static_cast<DiagnosticsRecorder*>(user_data);
    std::string line = diagnostic->severity == RKAU_SEVERITY_ERROR ? "error " : "warning ";
    line.append(diagnostic->file, diagnostic->file_length);
    line += ':' + std::to_string(diagnostic->line) + ':' + std::to_string(diagnostic->column) + ' ';
    line.append(diagnostic->message, diagnostic->message_length);
    self->lines_.push_back(std::move(line));
}

rkau_context_desc TestHost::context_desc() noexcept {
    rkau_context_desc desc;
    std::memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(rkau_context_desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = default_sample_rate;
    desc.channel_count = 2;
    desc.allocator = allocator.interface();
    desc.files = files.interface();
    desc.diagnostics = diagnostics.interface();
    desc.streams = streams.interface();
    return desc;
}

} // namespace rakit::test
