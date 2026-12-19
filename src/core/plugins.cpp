#include "core/plugins.hpp"

#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {
namespace {

// True for a name of a plug-in or a setting that the library takes: 1 to
// max_plugin_name_length bytes.
bool good_name(const char* name, std::size_t length) noexcept {
    return name != nullptr && length > 0 && length <= max_plugin_name_length;
}

bool good_setting(const rkau_effect_setting& setting) noexcept {
    if (!good_name(setting.name, setting.name_length) ||
        std::string_view(setting.name, setting.name_length) == "type") {
        return false;
    }
    return std::isfinite(setting.min_value) && std::isfinite(setting.max_value) &&
           std::isfinite(setting.default_value) && setting.min_value <= setting.max_value &&
           setting.default_value >= setting.min_value && setting.default_value <= setting.max_value;
}

// True when the settings have good names and values, each name once.
bool good_settings(std::span<const rkau_effect_setting> settings) noexcept {
    for (std::size_t index = 0; index < settings.size(); ++index) {
        if (!good_setting(settings[index])) {
            return false;
        }
        const std::string_view name(settings[index].name, settings[index].name_length);
        for (std::size_t earlier = 0; earlier < index; ++earlier) {
            if (name == std::string_view(settings[earlier].name, settings[earlier].name_length)) {
                return false;
            }
        }
    }
    return true;
}

// Opens the memory functions of a plug-in and marks a plug-in call for the
// time of one call.
class CallScope {
  public:
    CallScope(PluginMemory& memory, PluginCallDepth& depth) noexcept
        : memory_(&memory), depth_(&depth) {
        depth_->enter();
        memory_->open();
    }
    ~CallScope() {
        memory_->close();
        depth_->leave();
    }
    CallScope(const CallScope&) = delete;
    CallScope& operator=(const CallScope&) = delete;
    CallScope(CallScope&&) = delete;
    CallScope& operator=(CallScope&&) = delete;

  private:
    PluginMemory* memory_;
    PluginCallDepth* depth_;
};

} // namespace

void* PluginMemory::allocate(void* user_data, std::size_t size, std::size_t alignment) noexcept {
    auto* self = static_cast<PluginMemory*>(user_data);
    if (self->open_.load(std::memory_order_relaxed) == 0) {
        self->misused_.store(true, std::memory_order_relaxed);
        return nullptr;
    }
    return self->allocator_.allocate_block(size, alignment, RKAU_MEMORY_TAG_PLUGIN);
}

void PluginMemory::deallocate(void* user_data, void* memory, std::size_t size,
                              std::size_t alignment) noexcept {
    auto* self = static_cast<PluginMemory*>(user_data);
    if (self->open_.load(std::memory_order_relaxed) == 0) {
        self->misused_.store(true, std::memory_order_relaxed);
        return;
    }
    if (memory != nullptr) {
        self->allocator_.deallocate_block(memory, size, alignment, RKAU_MEMORY_TAG_PLUGIN);
    }
}

EffectType::EffectType(const rkau_effect_desc& desc, std::span<char> text,
                       const HostAllocator& allocator, PluginCallDepth& depth) noexcept
    : text_(text), user_data_(desc.user_data), create_(desc.create), process_(desc.process),
      set_settings_(desc.set_settings), destroy_(desc.destroy), memory_(allocator), depth_(&depth) {
    std::size_t offset = 0;
    const auto copy = [&](const char* from, std::size_t length) noexcept {
        std::memcpy(text.data() + offset, from, length);
        const std::string_view copied(text.data() + offset, length);
        offset += length;
        return copied;
    };
    name_ = copy(desc.name, desc.name_length);
    setting_count_ = desc.setting_count;
    for (std::uint32_t index = 0; index < desc.setting_count; ++index) {
        const rkau_effect_setting& setting = std::span(desc.settings, desc.setting_count)[index];
        settings_[index] = EffectSetting{
            .name = copy(setting.name, setting.name_length),
            .min_value = setting.min_value,
            .max_value = setting.max_value,
            .default_value = setting.default_value,
        };
    }
}

rkau_result EffectType::create(std::uint32_t sample_rate, std::uint32_t channel_count,
                               const float* settings, void** out_effect) noexcept {
    const CallScope scope(memory_, *depth_);
    const rkau_plugin_memory memory = memory_.view();
    *out_effect = nullptr;
    return create_(user_data_, sample_rate, channel_count, settings, &memory, out_effect);
}

void EffectType::destroy(void* effect) noexcept {
    const CallScope scope(memory_, *depth_);
    const rkau_plugin_memory memory = memory_.view();
    destroy_(user_data_, effect, &memory);
}

PluginRegistry::~PluginRegistry() {
    for (EffectType* type : effect_types()) {
        const std::span<char> text = type->text();
        allocator_.destroy(type, RKAU_MEMORY_TAG_PLUGIN);
        allocator_.deallocate_array(text.data(), text.size(), RKAU_MEMORY_TAG_PLUGIN);
    }
}

std::expected<void, Error> PluginRegistry::add_effect(const rkau_effect_desc& desc) noexcept {
    if (!good_name(desc.name, desc.name_length) || desc.create == nullptr ||
        desc.process == nullptr || desc.destroy == nullptr ||
        desc.setting_count > max_effect_settings ||
        (desc.settings == nullptr && desc.setting_count > 0)) {
        return std::unexpected(Error::invalid_argument);
    }
    const std::span<const rkau_effect_setting> settings(desc.settings, desc.setting_count);
    if (!good_settings(settings)) {
        return std::unexpected(Error::invalid_argument);
    }
    const std::string_view name(desc.name, desc.name_length);
    for (const EffectType* type : effect_types()) {
        if (type->name() == name) {
            return std::unexpected(Error::invalid_argument);
        }
    }
    if (effect_count_ == max_effect_types) {
        return std::unexpected(Error::pool_full);
    }
    std::size_t text_size = name.size();
    for (const rkau_effect_setting& setting : settings) {
        text_size += setting.name_length;
    }
    const std::expected<char*, Error> text =
        allocator_.allocate_array<char>(text_size, RKAU_MEMORY_TAG_PLUGIN);
    if (!text) {
        return std::unexpected(text.error());
    }
    const std::span<char> text_span(*text, text_size);
    const std::expected<EffectType*, Error> type =
        allocator_.create<EffectType>(RKAU_MEMORY_TAG_PLUGIN, desc, text_span, allocator_, depth_);
    if (!type) {
        allocator_.deallocate_array(*text, text_size, RKAU_MEMORY_TAG_PLUGIN);
        return std::unexpected(type.error());
    }
    effects_.at(effect_count_) = *type;
    ++effect_count_;
    return {};
}

void PluginRegistry::report_misuse(PluginWarning warn, void* user_data) noexcept {
    for (EffectType* type : effect_types()) {
        if (type->take_misuse()) {
            warn(user_data, MessageBuilder()
                                .append("the effect plug-in '")
                                .append(type->name())
                                .append("' used its memory functions outside its create and "
                                        "destroy calls")
                                .view());
        }
    }
}

} // namespace rakit::audio
