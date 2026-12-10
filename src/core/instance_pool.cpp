#include "core/instance_pool.hpp"

#include "codec/wav.hpp"
#include "core/command_queue.hpp"
#include "core/error.hpp"
#include "core/mixer.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace rakit::audio {
namespace {

constexpr unsigned generation_shift = 32;
constexpr std::uint64_t index_mask = 0xFFFFFFFFU;

} // namespace

InstancePool::InstancePool(std::span<Instance> instances, std::span<VoiceSlot> voices,
                           std::span<std::uint32_t> free_voices, CommandQueue& commands) noexcept
    : instances_(instances), voices_(voices), free_voices_(free_voices), commands_(&commands) {
    // Free lists that give the lowest index first.
    for (std::size_t index = instances_.size(); index-- > 0;) {
        instances_[index].next_free = first_free_;
        first_free_ = static_cast<std::uint32_t>(index);
    }
    for (std::size_t index = voices_.size(); index-- > 0;) {
        free_voices_[free_voice_count_++] = static_cast<std::uint32_t>(index);
    }
}

std::expected<std::uint64_t, Error> InstancePool::play(const VoiceStart& start) noexcept {
    const codec::DecodedSound* sound = start.sound;
    if (first_free_ == no_index || (sound != nullptr && free_voice_count_ == 0)) {
        return std::unexpected(Error::pool_full);
    }
    const std::uint32_t index = first_free_;
    Instance& instance = instances_[index];
    first_free_ = instance.next_free;
    std::uint32_t voice = no_index;
    if (sound != nullptr) {
        voice = free_voices_[--free_voice_count_];
    }
    instance.in_use = true;
    instance.start_sent = false;
    instance.stop_requested = false;
    instance.fade_frames = 0;
    instance.voice = voice;
    instance.start = start;
    add_pending(index);
    return (std::uint64_t{instance.generation} << generation_shift) | index;
}

std::expected<void, Error> InstancePool::stop(std::uint64_t handle,
                                              std::uint32_t fade_frames) noexcept {
    const std::expected<Instance*, Error> instance = find(handle);
    if (!instance) {
        return std::unexpected(instance.error());
    }
    (*instance)->stop_requested = true;
    (*instance)->fade_frames = fade_frames;
    add_pending(static_cast<std::uint32_t>(*instance - instances_.data()));
    return {};
}

void InstancePool::update() noexcept {
    // Instances whose voice finished end now, also when a stop waits. A
    // command that is still in the queue for the voice comes before each
    // later start on it, so the mixer ignores it.
    for (std::size_t index = 0; index < instances_.size(); ++index) {
        const Instance& instance = instances_[index];
        if (instance.in_use && instance.start_sent &&
            voices_[instance.voice].finished.load(std::memory_order_acquire) ==
                instance.start_number) {
            free_instance(static_cast<std::uint32_t>(index));
        }
    }
    while (first_pending_ != no_index) {
        const std::uint32_t index = first_pending_;
        Instance& instance = instances_[index];
        if (!instance.in_use) {
            // It ended above.
            first_pending_ = instance.next_pending;
            instance.in_pending = false;
            continue;
        }
        if (!instance.start_sent) {
            if (instance.stop_requested || instance.voice == no_index) {
                // It never started, so it ends at once.
                first_pending_ = instance.next_pending;
                instance.in_pending = false;
                free_instance(index);
                continue;
            }
            const std::uint32_t start_number = start_count_ == 0xFFFFFFFFU ? 1 : start_count_ + 1;
            if (!commands_->push(Command{
                    .type = CommandType::start,
                    .voice = instance.voice,
                    .start_number = start_number,
                    .sound = instance.start.sound,
                    .step = instance.start.step,
                    .gain = instance.start.gain,
                    .fade_frames = instance.start.fade_in_frames,
                    .loop = instance.start.loop,
                })) {
                break;
            }
            start_count_ = start_number;
            instance.start_number = start_number;
            instance.start_sent = true;
        }
        if (instance.stop_requested && !commands_->push(Command{
                                           .type = CommandType::stop,
                                           .voice = instance.voice,
                                           .fade_frames = instance.fade_frames,
                                       })) {
            break;
        }
        first_pending_ = instance.next_pending;
        instance.in_pending = false;
    }
    if (first_pending_ == no_index) {
        last_pending_ = no_index;
    }
}

std::expected<Instance*, Error> InstancePool::find(std::uint64_t handle) noexcept {
    const std::uint64_t index = handle & index_mask;
    const auto generation = static_cast<std::uint32_t>(handle >> generation_shift);
    if (generation == 0 || index >= instances_.size()) {
        return std::unexpected(Error::invalid_argument);
    }
    Instance& instance = instances_[index];
    if (!instance.in_use || instance.generation != generation) {
        return std::unexpected(Error::stale_handle);
    }
    return &instance;
}

void InstancePool::add_pending(std::uint32_t index) noexcept {
    Instance& instance = instances_[index];
    if (instance.in_pending) {
        return;
    }
    instance.in_pending = true;
    instance.next_pending = no_index;
    if (first_pending_ == no_index) {
        first_pending_ = index;
    } else {
        instances_[last_pending_].next_pending = index;
    }
    last_pending_ = index;
}

void InstancePool::free_instance(std::uint32_t index) noexcept {
    Instance& instance = instances_[index];
    if (instance.voice != no_index) {
        free_voice(instance.voice);
    }
    instance.in_use = false;
    instance.voice = no_index;
    instance.start = VoiceStart{};
    // Skip 0 when the count wraps, so that no handle is 0.
    ++instance.generation;
    if (instance.generation == 0) {
        instance.generation = 1;
    }
    instance.next_free = first_free_;
    first_free_ = index;
}

void InstancePool::free_voice(std::uint32_t voice) noexcept {
    free_voices_[free_voice_count_++] = voice;
}

} // namespace rakit::audio
