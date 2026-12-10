#include "test_host.hpp"

#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
    files_[std::move(path)] = std::move(text);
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
    *out_data = file->second.data();
    *out_size = file->second.size();
    ++self->live_files_;
    self->live_loads_.emplace(file->second.data(), file->second.size());
    ++self->loads_[file->first];
    return RKAU_OK;
}

void MemoryFiles::release(void* user_data, const void* data, std::size_t size) noexcept {
    auto* self = static_cast<MemoryFiles*>(user_data);
    for (auto [first, last] = self->live_loads_.equal_range(data); first != last; ++first) {
        if (first->second == size) {
            self->live_loads_.erase(first);
            --self->live_files_;
            return;
        }
    }
    ++self->errors_;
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
    return desc;
}

} // namespace rakit::test
