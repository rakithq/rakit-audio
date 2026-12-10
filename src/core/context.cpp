#include "core/context.hpp"

#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace rakit::audio {

std::expected<Context*, Error> Context::create(const HostAllocator& allocator,
                                               const ContextSettings& settings) noexcept {
    return allocator.create<Context>(RKAU_MEMORY_TAG_CONTEXT, allocator, settings);
}

void Context::destroy(Context* context) noexcept {
    context->allocator_.destroy(context, RKAU_MEMORY_TAG_CONTEXT);
}

void Context::render(float* out_frames, std::uint32_t frame_count) const noexcept {
    // The mixer works in blocks of a fixed size, so that its work memory has a
    // fixed size too. Block by block, the sample count of one call can never
    // be too large for size_t, also when size_t has 32 bits.
    constexpr std::uint32_t block_frames = 256;
    const std::size_t channels = settings_.channel_count;
    while (frame_count > 0) {
        const std::uint32_t frames = std::min(frame_count, block_frames);
        const std::span<float> block(out_frames, frames * channels);
        // Nothing plays yet, so the output is silence.
        std::ranges::fill(block, 0.0F);
        out_frames += block.size();
        frame_count -= frames;
    }
}

} // namespace rakit::audio
