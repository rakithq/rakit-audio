// The plug-ins of a context: the effect plug-ins that the host registers,
// with copies of their names and settings, and the memory functions that the
// library gives to them (docs/adr/0018-decoder-and-effect-plug-ins.md).
#pragma once

#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

constexpr std::uint32_t max_effect_types = RKAU_MAX_EFFECT_PLUGINS;
constexpr std::uint32_t max_effect_settings = RKAU_MAX_EFFECT_SETTINGS;
constexpr std::size_t max_plugin_name_length = RKAU_MAX_PLUGIN_NAME_LENGTH;

// Counts the plug-in calls on the game thread from their start to their end,
// also when one runs inside another one, so that the C API functions that must
// not run then can tell.
class PluginCallDepth {
  public:
    [[nodiscard]] bool in_call() const noexcept { return depth_ > 0; }
    void enter() noexcept { ++depth_; }
    void leave() noexcept { --depth_; }

  private:
    std::uint32_t depth_ = 0;
};

// The memory functions of one plug-in (rkau_plugin_memory). They work only
// while the library calls the plug-in on the game thread: at another time,
// allocate gives null and deallocate does nothing, and the plug-in is marked,
// so that the next update gives a warning.
class PluginMemory {
  public:
    explicit PluginMemory(const HostAllocator& allocator) noexcept : allocator_(allocator) {}

    // The C API view. It stays valid while this object exists.
    [[nodiscard]] rkau_plugin_memory view() noexcept {
        return rkau_plugin_memory{
            .user_data = this,
            .allocate = &PluginMemory::allocate,
            .deallocate = &PluginMemory::deallocate,
        };
    }

    // Makes the functions work, until close().
    void open() noexcept { open_.fetch_add(1, std::memory_order_relaxed); }
    void close() noexcept { open_.fetch_sub(1, std::memory_order_relaxed); }

    // True when the plug-in used the functions while they did not work, since
    // the last call. Any thread.
    [[nodiscard]] bool take_misuse() noexcept {
        return misused_.exchange(false, std::memory_order_relaxed);
    }

  private:
    static void* allocate(void* user_data, std::size_t size, std::size_t alignment) noexcept;
    static void deallocate(void* user_data, void* memory, std::size_t size,
                           std::size_t alignment) noexcept;

    HostAllocator allocator_;
    std::atomic<std::uint32_t> open_{0};
    std::atomic<bool> misused_{false};
};

// A number setting of an effect plug-in. The name is a copy of the library.
struct EffectSetting {
    std::string_view name;
    float min_value = 0.0F;
    float max_value = 0.0F;
    float default_value = 0.0F;
};

// One registered effect plug-in. Its address does not change until the
// context is destroyed.
class EffectType {
  public:
    // `desc` is a checked desc; `text` has a copy of its names, the name
    // first, then the names of the settings.
    EffectType(const rkau_effect_desc& desc, std::span<char> text, const HostAllocator& allocator,
               PluginCallDepth& depth) noexcept;

    [[nodiscard]] std::string_view name() const noexcept { return name_; }
    [[nodiscard]] std::span<const EffectSetting> settings() const noexcept {
        return std::span(settings_).first(setting_count_);
    }
    [[nodiscard]] std::span<char> text() const noexcept { return text_; }
    [[nodiscard]] bool can_set_settings() const noexcept { return set_settings_ != nullptr; }

    // Game thread: makes an effect with `settings`, one value for each
    // setting. Gives the result of the plug-in; on success, `out_effect` has
    // the effect.
    [[nodiscard]] rkau_result create(std::uint32_t sample_rate, std::uint32_t channel_count,
                                     const float* settings, void** out_effect) noexcept;
    // Game thread: destroys an effect from create().
    void destroy(void* effect) noexcept;
    // Audio thread: the calls of the plug-in that change the sound.
    void process(void* effect, float* frames, std::uint32_t frame_count) const noexcept {
        process_(user_data_, effect, frames, frame_count);
    }
    void set_settings(void* effect, const float* settings) const noexcept {
        set_settings_(user_data_, effect, settings);
    }

    // True when the plug-in used its memory functions at a wrong time since
    // the last call.
    [[nodiscard]] bool take_misuse() noexcept { return memory_.take_misuse(); }

  private:
    std::string_view name_;
    std::array<EffectSetting, max_effect_settings> settings_{};
    std::uint32_t setting_count_ = 0;
    std::span<char> text_;
    void* user_data_ = nullptr;
    decltype(rkau_effect_desc::create) create_ = nullptr;
    decltype(rkau_effect_desc::process) process_ = nullptr;
    decltype(rkau_effect_desc::set_settings) set_settings_ = nullptr;
    decltype(rkau_effect_desc::destroy) destroy_ = nullptr;
    PluginMemory memory_;
    PluginCallDepth* depth_;
};

// Gets a warning about a plug-in.
using PluginWarning = void (*)(void* user_data, std::string_view message) noexcept;

// The registered plug-ins of a context. Only the game thread uses it.
class PluginRegistry {
  public:
    explicit PluginRegistry(const HostAllocator& allocator) noexcept : allocator_(allocator) {}
    ~PluginRegistry();
    PluginRegistry(const PluginRegistry&) = delete;
    PluginRegistry& operator=(const PluginRegistry&) = delete;
    PluginRegistry(PluginRegistry&&) = delete;
    PluginRegistry& operator=(PluginRegistry&&) = delete;

    // Adds an effect plug-in. Gives Error::invalid_argument for a bad field
    // or a name that another effect plug-in has, Error::pool_full when there
    // are max_effect_types, and Error::out_of_memory.
    [[nodiscard]] std::expected<void, Error> add_effect(const rkau_effect_desc& desc) noexcept;

    // The effect plug-ins, in register order.
    [[nodiscard]] std::span<EffectType* const> effect_types() const noexcept {
        return std::span(effects_).first(effect_count_);
    }

    // True while a plug-in call on the game thread runs.
    [[nodiscard]] bool in_call() const noexcept { return depth_.in_call(); }

    // Gives a warning for each plug-in that used its memory functions at a
    // wrong time since the last call.
    void report_misuse(PluginWarning warn, void* user_data) noexcept;

  private:
    HostAllocator allocator_;
    PluginCallDepth depth_;
    std::array<EffectType*, max_effect_types> effects_{};
    std::uint32_t effect_count_ = 0;
};

} // namespace rakit::audio
