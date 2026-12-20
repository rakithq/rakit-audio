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
constexpr std::uint32_t max_decoder_types = RKAU_MAX_DECODER_PLUGINS;
constexpr std::uint32_t max_decoder_extensions = RKAU_MAX_DECODER_EXTENSIONS;
constexpr std::size_t max_decoder_magic_size = RKAU_MAX_DECODER_MAGIC_SIZE;
constexpr std::uint32_t max_decoder_frames = RKAU_MAX_DECODER_FRAMES;
// The alignment of the voice memory of a decoder plug-in.
constexpr std::size_t decoder_voice_alignment = 16;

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
static_assert(std::atomic<bool>::is_always_lock_free);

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
    // setting. When the plug-in fails, gives out_of_memory for its
    // RKAU_ERROR_OUT_OF_MEMORY, else invalid_file.
    [[nodiscard]] std::expected<void*, Error>
    create(std::uint32_t sample_rate, std::uint32_t channel_count, const float* settings) noexcept;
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

// One registered decoder plug-in. Its address does not change until the
// context is destroyed.
class DecoderType {
  public:
    // `desc` is a checked desc; `text` has a copy of its name, then of its
    // extensions.
    DecoderType(const rkau_decoder_desc& desc, std::span<char> text,
                PluginCallDepth& depth) noexcept;

    [[nodiscard]] std::string_view name() const noexcept { return name_; }
    [[nodiscard]] std::span<char> text() const noexcept { return text_; }
    // The bytes of the voice memory and the frames after it.
    [[nodiscard]] std::size_t slot_size() const noexcept;
    // The bytes of the voice memory, a multiple of decoder_voice_alignment:
    // the frames start there.
    [[nodiscard]] std::size_t voice_size() const noexcept;
    // True when the plug-in decodes the file at `path` that starts with
    // `start`.
    [[nodiscard]] bool fits(std::string_view path, std::string_view start) const noexcept;
    // True when the extension of `path` is one of the plug-in.
    [[nodiscard]] bool has_extension_of(std::string_view path) const noexcept;

    // Game thread: reads the start of a file. Gives true and `out_info` for a
    // file with a good format that the plug-in can decode.
    [[nodiscard]] bool open(std::string_view bytes, std::uint64_t file_size,
                            rkau_decoder_info& out_info) noexcept;
    // Audio thread, and the game thread in a GameCall: the calls of the
    // plug-in that decode.
    void seek(void* voice, const rkau_decoder_info& info, std::uint64_t frame,
              std::uint64_t& out_byte, std::uint64_t& out_skip) const noexcept {
        seek_(user_data_, voice, &info, frame, &out_byte, &out_skip);
    }
    [[nodiscard]] std::uint32_t decode(void* voice, const rkau_decoder_info& info,
                                       std::string_view bytes, float* frames,
                                       std::size_t& out_used) const noexcept {
        out_used = 0;
        const std::uint32_t count = decode_(user_data_, voice, &info, bytes.data(), bytes.size(),
                                            frames, max_decoder_frames, &out_used);
        return count;
    }

    // Marks a plug-in call on the game thread for its lifetime.
    class GameCall {
      public:
        explicit GameCall(const DecoderType& type) noexcept : depth_(type.depth_) {
            depth_->enter();
        }
        ~GameCall() { depth_->leave(); }
        GameCall(const GameCall&) = delete;
        GameCall& operator=(const GameCall&) = delete;
        GameCall(GameCall&&) = delete;
        GameCall& operator=(GameCall&&) = delete;

      private:
        PluginCallDepth* depth_;
    };

  private:
    std::string_view name_;
    std::array<std::string_view, max_decoder_extensions> extensions_{};
    std::uint32_t extension_count_ = 0;
    std::array<char, max_decoder_magic_size> magic_{};
    std::size_t magic_size_ = 0;
    std::size_t voice_memory_size_ = 0;
    std::span<char> text_;
    void* user_data_ = nullptr;
    decltype(rkau_decoder_desc::open) open_ = nullptr;
    decltype(rkau_decoder_desc::seek) seek_ = nullptr;
    decltype(rkau_decoder_desc::decode) decode_ = nullptr;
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

    // Adds a decoder plug-in, with the same errors as add_effect().
    [[nodiscard]] std::expected<void, Error> add_decoder(const rkau_decoder_desc& desc) noexcept;
    // The first decoder plug-in, in register order, for the file at `path`
    // that starts with `start`, or null.
    [[nodiscard]] DecoderType* find_decoder(std::string_view path,
                                            std::string_view start) const noexcept;
    // True when a decoder plug-in has the extension of `path`: the start of
    // the file then chooses.
    [[nodiscard]] bool may_decode(std::string_view path) const noexcept;
    // False when decoder plug-ins have the extension of `path`, and the
    // decoder slot of each of them is larger than `slot_size`.
    [[nodiscard]] bool may_fit(std::string_view path, std::size_t slot_size) const noexcept;

    // The effect plug-ins, in register order.
    [[nodiscard]] std::span<EffectType* const> effect_types() const noexcept {
        return std::span(effects_).first(effect_count_);
    }

    // True while a plug-in call on the game thread runs.
    [[nodiscard]] bool in_call() const noexcept { return depth_.in_call(); }

    // Gives a warning for each plug-in that used its memory functions at a
    // wrong time since the last call.
    void report_misuse(PluginWarning warn, void* user_data) const noexcept;

  private:
    HostAllocator allocator_;
    PluginCallDepth depth_;
    std::array<EffectType*, max_effect_types> effects_{};
    std::uint32_t effect_count_ = 0;
    std::array<DecoderType*, max_decoder_types> decoders_{};
    std::uint32_t decoder_count_ = 0;
};

} // namespace rakit::audio
