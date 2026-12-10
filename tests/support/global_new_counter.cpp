// Replaces the global operator new and delete of the test program, to count
// calls. The library must use the host allocator, so a library call must not
// change the count.
//
// Limit: a shared library on Windows has its own operator new, so the count
// sees only a static library there. CI tests the static library.
#include "global_new_counter.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <new>

namespace {

std::atomic<std::size_t> new_calls{0};

void* counted_allocate(std::size_t size) noexcept {
    new_calls.fetch_add(1, std::memory_order_relaxed);
    void* memory = std::malloc(size == 0 ? 1 : size);
    if (memory == nullptr) {
        std::abort();
    }
    return memory;
}

void* counted_allocate_aligned(std::size_t size, std::align_val_t alignment) noexcept {
    new_calls.fetch_add(1, std::memory_order_relaxed);
    const auto align = static_cast<std::size_t>(alignment);
    // Room for the original pointer in front of the block, plus room to align.
    void* base = std::malloc(size + align + sizeof(void*));
    if (base == nullptr) {
        std::abort();
    }
    const auto first = reinterpret_cast<std::uintptr_t>(base) + sizeof(void*);
    const std::uintptr_t aligned = (first + (align - 1)) & ~(std::uintptr_t{align} - 1);
    void** memory = reinterpret_cast<void**>(aligned);
    memory[-1] = base;
    return static_cast<void*>(memory);
}

void release_aligned(void* memory) noexcept {
    if (memory != nullptr) {
        std::free(static_cast<void**>(memory)[-1]);
    }
}

} // namespace

std::size_t rakit::test::global_new_calls() noexcept {
    return new_calls.load(std::memory_order_relaxed);
}

void* operator new(std::size_t size) {
    return counted_allocate(size);
}
void* operator new[](std::size_t size) {
    return counted_allocate(size);
}
void* operator new(std::size_t size, const std::nothrow_t& /*tag*/) noexcept {
    return counted_allocate(size);
}
void* operator new[](std::size_t size, const std::nothrow_t& /*tag*/) noexcept {
    return counted_allocate(size);
}
void* operator new(std::size_t size, std::align_val_t alignment) {
    return counted_allocate_aligned(size, alignment);
}
void* operator new[](std::size_t size, std::align_val_t alignment) {
    return counted_allocate_aligned(size, alignment);
}
void* operator new(std::size_t size, std::align_val_t alignment,
                   const std::nothrow_t& /*tag*/) noexcept {
    return counted_allocate_aligned(size, alignment);
}
void* operator new[](std::size_t size, std::align_val_t alignment,
                     const std::nothrow_t& /*tag*/) noexcept {
    return counted_allocate_aligned(size, alignment);
}

void operator delete(void* memory) noexcept {
    std::free(memory);
}
void operator delete[](void* memory) noexcept {
    std::free(memory);
}
void operator delete(void* memory, std::size_t /*size*/) noexcept {
    std::free(memory);
}
void operator delete[](void* memory, std::size_t /*size*/) noexcept {
    std::free(memory);
}
void operator delete(void* memory, const std::nothrow_t& /*tag*/) noexcept {
    std::free(memory);
}
void operator delete[](void* memory, const std::nothrow_t& /*tag*/) noexcept {
    std::free(memory);
}
void operator delete(void* memory, std::align_val_t /*alignment*/) noexcept {
    release_aligned(memory);
}
void operator delete[](void* memory, std::align_val_t /*alignment*/) noexcept {
    release_aligned(memory);
}
void operator delete(void* memory, std::size_t /*size*/, std::align_val_t /*alignment*/) noexcept {
    release_aligned(memory);
}
void operator delete[](void* memory, std::size_t /*size*/,
                       std::align_val_t /*alignment*/) noexcept {
    release_aligned(memory);
}
void operator delete(void* memory, std::align_val_t /*alignment*/,
                     const std::nothrow_t& /*tag*/) noexcept {
    release_aligned(memory);
}
void operator delete[](void* memory, std::align_val_t /*alignment*/,
                       const std::nothrow_t& /*tag*/) noexcept {
    release_aligned(memory);
}
