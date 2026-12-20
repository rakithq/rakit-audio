#include "core/plugins.hpp"

#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <atomic>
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

// True for a file name extension that the library takes: a name with no
// dot and no path separator.
bool good_extension(const rkau_file_extension& extension) noexcept {
    if (!good_name(extension.text, extension.length)) {
        return false;
    }
    return std::string_view(extension.text, extension.length).find_first_of("./\\") ==
           std::string_view::npos;
}

bool good_decoder(const rkau_decoder_desc& desc) noexcept {
    if (!good_name(desc.name, desc.name_length) || desc.open == nullptr || desc.seek == nullptr ||
        desc.decode == nullptr || desc.extensions == nullptr || desc.extension_count == 0 ||
        desc.extension_count > max_decoder_extensions || desc.magic_size > max_decoder_magic_size ||
        (desc.magic == nullptr && desc.magic_size > 0)) {
        return false;
    }
    return std::ranges::all_of(std::span(desc.extensions, desc.extension_count), good_extension);
}

// The ASCII lower case of a character.
char lower(char character) noexcept {
    return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a')
                                                : character;
}

// True when the two texts are the same, with no regard to the case of ASCII
// letters.
bool same_ignoring_case(std::string_view first, std::string_view second) noexcept {
    return std::ranges::equal(
        first, second, [](char one, char other) noexcept { return lower(one) == lower(other); });
}

// The extension of the file name at the end of `path`, without the dot, or
// empty.
std::string_view extension_of(std::string_view path) noexcept {
    const std::size_t dot = path.find_last_of('.');
    const std::size_t separator = path.find_last_of("/\\");
    if (dot == std::string_view::npos || (separator != std::string_view::npos && separator > dot)) {
        return {};
    }
    return path.substr(dot + 1);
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
    // The C interface gives null for each failure.
    const std::expected<void*, Error> memory =
        self->allocator_.allocate_block(size, alignment, RKAU_MEMORY_TAG_PLUGIN);
    return memory ? *memory : nullptr;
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
    : setting_count_(desc.setting_count), text_(text), user_data_(desc.user_data),
      create_(desc.create), process_(desc.process), set_settings_(desc.set_settings),
      destroy_(desc.destroy), memory_(allocator), depth_(&depth) {
    std::size_t offset = 0;
    const auto copy = [&](const char* from, std::size_t length) noexcept {
        std::memcpy(text.data() + offset, from, length);
        const std::string_view copied(text.data() + offset, length);
        offset += length;
        return copied;
    };
    name_ = copy(desc.name, desc.name_length);
    for (std::uint32_t index = 0; index < desc.setting_count; ++index) {
        const rkau_effect_setting& setting = std::span(desc.settings, desc.setting_count)[index];
        settings_.at(index) = EffectSetting{
            .name = copy(setting.name, setting.name_length),
            .min_value = setting.min_value,
            .max_value = setting.max_value,
            .default_value = setting.default_value,
        };
    }
}

std::expected<void*, Error> EffectType::create(std::uint32_t sample_rate,
                                               std::uint32_t channel_count,
                                               const float* settings) noexcept {
    const CallScope scope(memory_, *depth_);
    const rkau_plugin_memory memory = memory_.view();
    void* effect = nullptr;
    const rkau_result result =
        create_(user_data_, sample_rate, channel_count, settings, &memory, &effect);
    if (result == RKAU_ERROR_OUT_OF_MEMORY) {
        return std::unexpected(Error::out_of_memory);
    }
    if (result != RKAU_OK) {
        return std::unexpected(Error::invalid_file);
    }
    return effect;
}

void EffectType::destroy(void* effect) noexcept {
    const CallScope scope(memory_, *depth_);
    const rkau_plugin_memory memory = memory_.view();
    destroy_(user_data_, effect, &memory);
}

DecoderType::DecoderType(const rkau_decoder_desc& desc, std::span<char> text,
                         PluginCallDepth& depth) noexcept
    : extension_count_(desc.extension_count), magic_size_(desc.magic_size),
      voice_memory_size_(desc.voice_memory_size), text_(text), user_data_(desc.user_data),
      open_(desc.open), seek_(desc.seek), decode_(desc.decode), depth_(&depth) {
    std::size_t offset = 0;
    const auto copy = [&](const char* from, std::size_t length) noexcept {
        std::memcpy(text.data() + offset, from, length);
        const std::string_view copied(text.data() + offset, length);
        offset += length;
        return copied;
    };
    name_ = copy(desc.name, desc.name_length);
    const std::span<const rkau_file_extension> extensions(desc.extensions, desc.extension_count);
    for (std::size_t index = 0; index < extensions.size(); ++index) {
        extensions_.at(index) = copy(extensions[index].text, extensions[index].length);
    }
    if (desc.magic_size > 0) {
        std::memcpy(magic_.data(), desc.magic, desc.magic_size);
    }
}

std::size_t DecoderType::voice_size() const noexcept {
    // Saturates, so that a plug-in with too much memory does not fit.
    if (voice_memory_size_ > SIZE_MAX / 2) {
        return SIZE_MAX / 2;
    }
    return (voice_memory_size_ + decoder_voice_alignment - 1) / decoder_voice_alignment *
           decoder_voice_alignment;
}

std::size_t DecoderType::slot_size() const noexcept {
    return voice_size() + (std::size_t{max_decoder_frames} * 2 * sizeof(float));
}

bool DecoderType::has_extension_of(std::string_view path) const noexcept {
    const std::string_view extension = extension_of(path);
    return std::ranges::any_of(
        std::span(extensions_).first(extension_count_),
        [&](std::string_view known) noexcept { return same_ignoring_case(known, extension); });
}

bool DecoderType::fits(std::string_view path, std::string_view start) const noexcept {
    return has_extension_of(path) && start.size() >= magic_size_ &&
           std::memcmp(start.data(), magic_.data(), magic_size_) == 0;
}

bool DecoderType::open(std::string_view bytes, std::uint64_t file_size,
                       rkau_decoder_info& out_info) noexcept {
    rkau_decoder_info info{};
    rkau_result result = RKAU_ERROR_INVALID_FILE;
    {
        const GameCall call(*this);
        result = open_(user_data_, bytes.data(), bytes.size(), file_size, &info);
    }
    constexpr std::uint32_t min_rate = 1000;
    constexpr std::uint32_t max_rate = 384000;
    if (result != RKAU_OK || info.channel_count < 1 || info.channel_count > 2 ||
        info.sample_rate < min_rate || info.sample_rate > max_rate ||
        info.data_offset > file_size || info.data_size > file_size - info.data_offset) {
        return false;
    }
    out_info = info;
    return true;
}

PluginRegistry::~PluginRegistry() {
    for (EffectType* type : effect_types()) {
        const std::span<char> text = type->text();
        allocator_.destroy(type, RKAU_MEMORY_TAG_PLUGIN);
        allocator_.deallocate_array(text.data(), text.size(), RKAU_MEMORY_TAG_PLUGIN);
    }
    for (DecoderType* type : std::span(decoders_).first(decoder_count_)) {
        const std::span<char> text = type->text();
        allocator_.destroy(type, RKAU_MEMORY_TAG_PLUGIN);
        allocator_.deallocate_array(text.data(), text.size(), RKAU_MEMORY_TAG_PLUGIN);
    }
}

std::expected<void, Error> PluginRegistry::add_decoder(const rkau_decoder_desc& desc) noexcept {
    if (!good_decoder(desc)) {
        return std::unexpected(Error::invalid_argument);
    }
    const std::string_view name(desc.name, desc.name_length);
    for (const DecoderType* type : std::span(decoders_).first(decoder_count_)) {
        if (type->name() == name) {
            return std::unexpected(Error::invalid_argument);
        }
    }
    if (decoder_count_ == max_decoder_types) {
        return std::unexpected(Error::pool_full);
    }
    std::size_t text_size = name.size();
    for (const rkau_file_extension& extension : std::span(desc.extensions, desc.extension_count)) {
        text_size += extension.length;
    }
    const std::expected<char*, Error> text =
        allocator_.allocate_array<char>(text_size, RKAU_MEMORY_TAG_PLUGIN);
    if (!text) {
        return std::unexpected(text.error());
    }
    const std::expected<DecoderType*, Error> type = allocator_.create<DecoderType>(
        RKAU_MEMORY_TAG_PLUGIN, desc, std::span(*text, text_size), depth_);
    if (!type) {
        allocator_.deallocate_array(*text, text_size, RKAU_MEMORY_TAG_PLUGIN);
        return std::unexpected(type.error());
    }
    decoders_.at(decoder_count_) = *type;
    ++decoder_count_;
    return {};
}

bool PluginRegistry::may_decode(std::string_view path) const noexcept {
    return std::ranges::any_of(
        std::span(decoders_).first(decoder_count_),
        [&](const DecoderType* type) noexcept { return type->has_extension_of(path); });
}

bool PluginRegistry::may_fit(std::string_view path, std::size_t slot_size) const noexcept {
    const std::span<DecoderType* const> types = std::span(decoders_).first(decoder_count_);
    return std::ranges::none_of(
               types,
               [&](const DecoderType* type) noexcept { return type->has_extension_of(path); }) ||
           std::ranges::any_of(types, [&](const DecoderType* type) noexcept {
               return type->has_extension_of(path) && type->slot_size() <= slot_size;
           });
}

DecoderType* PluginRegistry::find_decoder(std::string_view path,
                                          std::string_view start) const noexcept {
    for (DecoderType* type : std::span(decoders_).first(decoder_count_)) {
        if (type->fits(path, start)) {
            return type;
        }
    }
    return nullptr;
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

void PluginRegistry::report_misuse(PluginWarning warn, void* user_data) const noexcept {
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
