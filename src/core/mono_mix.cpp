#include "core/mono_mix.hpp"

#include "core/output_format.hpp"

#include <cstddef>
#include <cstdint>

namespace rakit::audio {

void MonoMix::process(float* frames, std::uint32_t frame_count,
                      std::uint32_t channel_count) noexcept {
    if (!mono_ && level_ == 0) {
        return;
    }
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        if (mono_ && level_ < ramp_frames_) {
            ++level_;
        } else if (!mono_ && level_ > 0) {
            --level_;
        }
        float* samples = frames + (std::size_t{frame} * channel_count);
        float sum = 0.0F;
        for (std::uint32_t channel = 0; channel < channel_count; ++channel) {
            if (channel != low_frequency_channel) {
                sum += samples[channel];
            }
        }
        const float mono = 0.5F * sum;
        const float part = static_cast<float>(level_) / static_cast<float>(ramp_frames_);
        for (std::uint32_t channel = 0; channel < channel_count; ++channel) {
            if (channel != low_frequency_channel) {
                const float target = channel < 2 ? mono : 0.0F;
                samples[channel] = (samples[channel] * (1.0F - part)) + (target * part);
            }
        }
    }
}

} // namespace rakit::audio
