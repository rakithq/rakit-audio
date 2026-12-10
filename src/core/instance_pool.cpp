#include "core/instance_pool.hpp"

#include "core/command_queue.hpp"
#include "core/error.hpp"
#include "core/mixer.hpp"
#include "core/source_pool.hpp"
#include "core/voice_source.hpp"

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
                           std::span<std::uint32_t> free_voices, CommandQueue& commands,
                           SourcePool& sources) noexcept
    : instances_(instances), voices_(voices), free_voices_(free_voices), commands_(&commands),
      sources_(&sources) {
    // Free lists that give the lowest index first.
    for (std::size_t index = instances_.size(); index-- > 0;) {
        instances_[index].next_free = first_free_;
        first_free_ = static_cast<std::uint32_t>(index);
    }
    for (std::size_t index = voices_.size(); index-- > 0;) {
        free_voices_[free_voice_count_++] = static_cast<std::uint32_t>(index);
    }
}

std::expected<std::uint64_t, Error> InstancePool::play(const SoundData* sound, bool loop) noexcept {
    if (first_free_ == no_index || (sound != nullptr && free_voice_count_ == 0)) {
        return std::unexpected(Error::pool_full);
    }
    SourceTicket source;
    if (sound != nullptr) {
        const std::expected<SourceTicket, Error> reserved = sources_->reserve(*sound);
        if (!reserved) {
            return std::unexpected(reserved.error());
        }
        source = *reserved;
    }
    const std::uint32_t index = first_free_;
    Instance& instance = instances_[index];
    first_free_ = instance.next_free;
    std::uint32_t voice = no_index;
    if (sound != nullptr) {
        voice = free_voices_[--free_voice_count_];
        // The mixer does not use a free voice, and the start command makes
        // this store visible to it.
        voices_[voice].finished.store(false, std::memory_order_relaxed);
    }
    instance.in_use = true;
    instance.start_sent = false;
    instance.stop_requested = false;
    instance.fade_frames = 0;
    instance.voice = voice;
    instance.sound = sound;
    instance.loop = loop;
    instance.source = source;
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
            voices_[instance.voice].finished.load(std::memory_order_acquire)) {
            free_instance(static_cast<std::uint32_t>(index));
        }
    }
    // A walk over the pending list that keeps the instances that wait.
    std::uint32_t previous = no_index;
    std::uint32_t index = first_pending_;
    const auto keep = [&] noexcept {
        previous = index;
        index = instances_[index].next_pending;
    };
    const auto remove = [&] noexcept {
        Instance& instance = instances_[index];
        const std::uint32_t next = instance.next_pending;
        if (previous == no_index) {
            first_pending_ = next;
        } else {
            instances_[previous].next_pending = next;
        }
        if (last_pending_ == index) {
            last_pending_ = previous;
        }
        instance.in_pending = false;
        index = next;
    };
    while (index != no_index) {
        if (!instances_[index].in_use) {
            // It ended above.
            remove();
            continue;
        }
        const PendingStep step = send(index);
        if (step == PendingStep::queue_full) {
            break;
        }
        if (step == PendingStep::wait) {
            keep();
            continue;
        }
        const std::uint32_t sent = index;
        remove();
        if (step == PendingStep::ended) {
            free_instance(sent);
        }
    }
}

InstancePool::PendingStep InstancePool::send(std::uint32_t index) noexcept {
    Instance& instance = instances_[index];
    if (!instance.start_sent) {
        if (instance.stop_requested || instance.voice == no_index) {
            // It never started, so it ends at once.
            return PendingStep::ended;
        }
        SourceStart start;
        const Prepare prepared =
            sources_->prepare(instance.source, *instance.sound, instance.loop, start);
        if (prepared == Prepare::wait) {
            return PendingStep::wait;
        }
        if (prepared == Prepare::failed) {
            return PendingStep::ended;
        }
        if (!commands_->push(Command{
                .type = CommandType::start,
                .voice = instance.voice,
                .source = start,
                .fade_frames = 0,
            })) {
            // A source that is ready stays ready until the next update.
            return PendingStep::queue_full;
        }
        instance.start_sent = true;
    }
    if (instance.stop_requested) {
        Command stop;
        stop.type = CommandType::stop;
        stop.voice = instance.voice;
        stop.fade_frames = instance.fade_frames;
        if (!commands_->push(stop)) {
            return PendingStep::queue_full;
        }
    }
    return PendingStep::done;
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
    sources_->release(instance.source);
    instance.in_use = false;
    instance.voice = no_index;
    instance.sound = nullptr;
    instance.source = SourceTicket{};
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
