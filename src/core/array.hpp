#pragma once

#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <type_traits>
#include <utility>

namespace rakit::audio {

// A growable array in memory from the host allocator. T must be trivial, so
// that the array can copy its items as bytes.
template <class T> class Array {
    static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T>);

  public:
    Array(const HostAllocator& allocator, rkau_memory_tag tag) noexcept
        : allocator_(allocator), tag_(tag) {}
    ~Array() { release(); }
    Array(const Array&) = delete;
    Array& operator=(const Array&) = delete;
    Array(Array&&) = delete;
    Array& operator=(Array&&) = delete;

    // Makes the capacity at least `capacity`. The items stay.
    std::expected<void, Error> reserve(std::size_t capacity) noexcept {
        if (capacity <= capacity_) {
            return {};
        }
        const std::expected<T*, Error> items = allocator_.allocate_array<T>(capacity, tag_);
        if (!items) {
            return std::unexpected(items.error());
        }
        std::copy_n(items_, size_, *items);
        release();
        items_ = *items;
        capacity_ = capacity;
        return {};
    }

    // Makes room for `count` more items. When they do not fit, doubles the
    // capacity at least, so that a series of calls allocates only a few
    // times.
    std::expected<void, Error> reserve_more(std::size_t count) noexcept {
        constexpr std::size_t minimum_capacity = 8;
        const std::size_t needed = size_ + count;
        if (needed <= capacity_) {
            return {};
        }
        return reserve(std::max({needed, capacity_ * 2, minimum_capacity}));
    }

    std::expected<void, Error> push_back(const T& item) noexcept {
        if (const std::expected<void, Error> reserved = reserve_more(1); !reserved) {
            return reserved;
        }
        items_[size_] = item;
        ++size_;
        return {};
    }

    // Adds an item when the capacity has room for it, with no allocation.
    // Does nothing when it has no room: use it only where the caller reserved
    // enough room before.
    void push_back_within_capacity(const T& item) noexcept {
        if (size_ < capacity_) {
            items_[size_] = item;
            ++size_;
        }
    }

    // Adds all `items` when the capacity has room for them, with no
    // allocation. Does nothing when it has no room.
    void append_within_capacity(std::span<const T> items) noexcept {
        if (items.size() <= capacity_ - size_) {
            std::ranges::copy(items, items_ + size_);
            size_ += items.size();
        }
    }

    // Removes the items from `size` to the end. Does nothing when `size` is
    // not smaller than the size.
    void truncate(std::size_t size) noexcept { size_ = std::min(size, size_); }

    // Removes all items and gives their memory back.
    void reset() noexcept {
        release();
        size_ = 0;
        capacity_ = 0;
    }

    // Exchanges the items and the memory of two arrays with the same memory
    // tag.
    void swap(Array& other) noexcept {
        std::swap(items_, other.items_);
        std::swap(size_, other.size_);
        std::swap(capacity_, other.capacity_);
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] T& operator[](std::size_t index) noexcept { return items_[index]; }
    [[nodiscard]] const T& operator[](std::size_t index) const noexcept { return items_[index]; }
    [[nodiscard]] std::span<T> span() noexcept { return {items_, size_}; }
    [[nodiscard]] std::span<const T> span() const noexcept { return {items_, size_}; }

  private:
    void release() noexcept {
        if (items_ != nullptr) {
            allocator_.deallocate_array(items_, capacity_, tag_);
            items_ = nullptr;
        }
    }

    HostAllocator allocator_;
    rkau_memory_tag tag_;
    T* items_ = nullptr;
    std::size_t size_ = 0;
    std::size_t capacity_ = 0;
};

// Copies `count` items of `from` from `first` to the end of `target`, which
// has room for them, and moves `first` to their new place.
template <class T>
void copy_items(const Array<T>& from, std::uint32_t& first, std::uint32_t count,
                Array<T>& target) noexcept {
    const std::span<const T> items = from.span().subspan(first, count);
    first = static_cast<std::uint32_t>(target.size());
    target.append_within_capacity(items);
}

} // namespace rakit::audio
