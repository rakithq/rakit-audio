#pragma once

#include "core/error.hpp"
#include "rakit_audio.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <new> // IWYU pragma: keep (placement new in create())
#include <type_traits>
#include <utility>

namespace rakit::audio {

// The memory source of a context: the allocator that the host gave. All
// memory of the library comes from here.
class HostAllocator {
  public:
    explicit HostAllocator(const rkau_allocator& allocator) noexcept : allocator_(allocator) {}

    // The callbacks of the host that this allocator calls.
    [[nodiscard]] const rkau_allocator& callbacks() const noexcept { return allocator_; }

    // Makes a T in memory from this allocator. Gives Error::out_of_memory when
    // the host has no memory, and Error::invalid_argument when the host gives
    // a block without the alignment of T: a T there is undefined behavior.
    template <class T, class... Args>
    [[nodiscard]] std::expected<T*, Error> create(rkau_memory_tag tag,
                                                  Args&&... args) const noexcept {
        const std::expected<void*, Error> memory = allocate_aligned<T>(1, tag);
        if (!memory) {
            return std::unexpected(memory.error());
        }
        return ::new (*memory) T(std::forward<Args>(args)...);
    }

    // Destroys a T from create() and releases its memory. Takes a copy of
    // this allocator first, so that T can own the allocator it came from.
    template <class T> void destroy(T* object, rkau_memory_tag tag) const noexcept {
        const HostAllocator self = *this;
        object->~T();
        self.deallocate(object, sizeof(T), alignof(T), tag);
    }

    // Gets memory for `count` objects of T, with no objects made in it. T must
    // be trivial, so that the memory can be used as an array of T at once.
    // Gives the same errors as create().
    template <class T>
    [[nodiscard]] std::expected<T*, Error> allocate_array(std::size_t count,
                                                          rkau_memory_tag tag) const noexcept {
        static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T>);
        const std::expected<void*, Error> memory = allocate_aligned<T>(count, tag);
        if (!memory) {
            return std::unexpected(memory.error());
        }
        return static_cast<T*>(*memory);
    }

    // Makes `count` objects of T with their default constructor, for types
    // that allocate_array() cannot take, such as a struct with an atomic.
    template <class T>
    [[nodiscard]] std::expected<T*, Error> create_array(std::size_t count,
                                                        rkau_memory_tag tag) const noexcept {
        static_assert(std::is_nothrow_default_constructible_v<T> &&
                      std::is_trivially_destructible_v<T>);
        const std::expected<void*, Error> memory = allocate_aligned<T>(count, tag);
        if (!memory) {
            return std::unexpected(memory.error());
        }
        auto* objects = static_cast<T*>(*memory);
        for (std::size_t index = 0; index < count; ++index) {
            ::new (static_cast<void*>(objects + index)) T();
        }
        return objects;
    }

    // Releases memory from allocate_array() or create_array() with the same
    // count and tag.
    template <class T>
    void deallocate_array(T* memory, std::size_t count, rkau_memory_tag tag) const noexcept {
        deallocate(static_cast<void*>(memory), count * sizeof(T), alignof(T), tag);
    }

    // A block of `size` bytes with `alignment`, which must be a power of
    // two, for memory of plug-ins.
    [[nodiscard]] std::expected<void*, Error>
    allocate_block(std::size_t size, std::size_t alignment, rkau_memory_tag tag) const noexcept {
        if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
            return std::unexpected(Error::invalid_argument);
        }
        void* memory = allocate(size, alignment, tag);
        if (memory == nullptr) {
            return std::unexpected(Error::out_of_memory);
        }
        if (reinterpret_cast<std::uintptr_t>(memory) % alignment != 0) {
            deallocate(memory, size, alignment, tag);
            return std::unexpected(Error::invalid_argument);
        }
        return memory;
    }

    // Releases a block from allocate_block() with the same size, alignment
    // and tag.
    void deallocate_block(void* memory, std::size_t size, std::size_t alignment,
                          rkau_memory_tag tag) const noexcept {
        deallocate(memory, size, alignment, tag);
    }

  private:
    // Memory for `count` objects of T. Gives Error::out_of_memory when the
    // host has no memory or the size does not fit in size_t, and
    // Error::invalid_argument when the host gives a block without the
    // alignment of T: a T there is undefined behavior.
    template <class T>
    [[nodiscard]] std::expected<void*, Error> allocate_aligned(std::size_t count,
                                                               rkau_memory_tag tag) const noexcept {
        if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
            return std::unexpected(Error::out_of_memory);
        }
        void* memory = allocate(count * sizeof(T), alignof(T), tag);
        if (memory == nullptr) {
            return std::unexpected(Error::out_of_memory);
        }
        if (reinterpret_cast<std::uintptr_t>(memory) % alignof(T) != 0) {
            deallocate(memory, count * sizeof(T), alignof(T), tag);
            return std::unexpected(Error::invalid_argument);
        }
        return memory;
    }

    // The host callbacks give null when there is no memory. Only the functions
    // above call them, and they change null to an Error.
    [[nodiscard]] void* allocate(std::size_t size, std::size_t alignment,
                                 rkau_memory_tag tag) const noexcept {
        return allocator_.allocate(allocator_.user_data, size, alignment, tag);
    }

    void deallocate(void* memory, std::size_t size, std::size_t alignment,
                    rkau_memory_tag tag) const noexcept {
        allocator_.deallocate(allocator_.user_data, memory, size, alignment, tag);
    }

    rkau_allocator allocator_;
};

} // namespace rakit::audio
