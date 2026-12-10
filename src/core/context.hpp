#pragma once

#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <cstdint>
#include <expected>

namespace rakit::audio {

// The output format and the host interfaces of a context, after the C API
// layer checked them.
struct ContextSettings {
    std::uint32_t sample_rate = 0;
    std::uint32_t channel_count = 0;
    rkau_file_interface files{};
    rkau_diagnostic_callback diagnostics{};
};

// All state of one context. The C API handle rkau_context points to it.
class Context {
  public:
    // Makes a context in memory from `allocator`.
    [[nodiscard]] static std::expected<Context*, Error>
    create(const HostAllocator& allocator, const ContextSettings& settings) noexcept;
    // Destroys a context from create() and releases all of its memory.
    static void destroy(Context* context) noexcept;

    Context(const HostAllocator& allocator, const ContextSettings& settings) noexcept
        : allocator_(allocator), settings_(settings) {}

    [[nodiscard]] std::uint32_t channel_count() const noexcept { return settings_.channel_count; }

    // Fills `out_frames` with the next `frame_count` frames of the output:
    // channel_count() interleaved samples for each frame. It never allocates
    // and never waits, because the audio thread calls it.
    void render(float* out_frames, std::uint32_t frame_count) const noexcept;

  private:
    HostAllocator allocator_;
    ContextSettings settings_;
};

} // namespace rakit::audio
