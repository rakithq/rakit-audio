// The bus levels of the debug tools (docs/adr/0019-debug-data.md).
#pragma once

#include "core/debug_data.hpp"
#include "core/effects.hpp"
#include "core/published_words.hpp"
#include "data/mix_reader.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

// Measures the peak and the RMS of each channel of each bus in windows. The
// audio thread measures and publishes the levels at the end of each window;
// the game thread reads the levels of the last complete window.
class BusMeter {
  public:
    // The levels of one bus.
    struct Levels {
        std::array<float, max_channels> peak{};
        std::array<float, max_channels> rms{};
    };

    // `channel_count` is 1 to max_channels, and `window_frames` the length
    // of a window, 1 or more.
    BusMeter(std::uint32_t channel_count, std::uint32_t window_frames) noexcept
        : channel_count_(channel_count), window_frames_(window_frames),
          published_(words_, last_read_) {}
    ~BusMeter() = default;
    // The published words point to a member.
    BusMeter(const BusMeter&) = delete;
    BusMeter& operator=(const BusMeter&) = delete;
    BusMeter(BusMeter&&) = delete;
    BusMeter& operator=(BusMeter&&) = delete;

    // Audio thread: starts a new window from now.
    void reset() noexcept {
        std::ranges::fill(sums_, Sum());
        frames_ = 0;
    }

    // Audio thread: measures `frame_count` frames of the output of the bus
    // with the index `bus`, with the channels of each frame side by side.
    void measure(std::uint32_t bus, const float* frames, std::uint32_t frame_count) noexcept {
        const std::span<Sum> sums =
            std::span(sums_).subspan(std::size_t{bus} * max_channels, channel_count_);
        const std::span<const float> samples(frames, std::size_t{frame_count} * channel_count_);
        for (std::size_t index = 0; index < samples.size(); ++index) {
            const float sample = samples[index];
            Sum& sum = sums[index % channel_count_];
            sum.peak = std::max(sum.peak, std::abs(sample));
            sum.squares += static_cast<double>(sample) * static_cast<double>(sample);
        }
    }

    // Audio thread: the end of a mixer block of `frame_count` frames of the
    // graph with the number `graph` and `bus_count` buses. Publishes the
    // levels when the window is complete.
    void end_block(std::uint32_t frame_count, std::uint32_t bus_count,
                   std::uint32_t graph) noexcept {
        frames_ += frame_count;
        if (frames_ < window_frames_) {
            return;
        }
        published_.begin_write();
        for (std::size_t bus = 0; bus < bus_count; ++bus) {
            const std::size_t first = bus * bus_words;
            published_.write(first, std::uint64_t{graph} + 1);
            for (std::size_t channel = 0; channel < channel_count_; ++channel) {
                const Sum& sum = std::span(sums_)[(bus * max_channels) + channel];
                const auto rms =
                    static_cast<float>(std::sqrt(sum.squares / static_cast<double>(frames_)));
                published_.write(
                    first + 1 + channel,
                    std::uint64_t{std::bit_cast<std::uint32_t>(sum.peak)} |
                        (std::uint64_t{std::bit_cast<std::uint32_t>(rms)} << rms_shift));
            }
        }
        published_.end_write();
        reset();
    }

    // Game thread: the levels of the bus with the index `bus` in the last
    // complete window of the graph with the number `graph`, or 0 when there
    // is none.
    [[nodiscard]] Levels levels(std::uint32_t bus, std::uint32_t graph) const noexcept {
        std::array<std::uint64_t, bus_words> words{};
        Levels levels;
        if (bus >= data::max_buses) {
            return levels;
        }
        published_.read(std::size_t{bus} * bus_words, std::span(words).first(channel_count_ + 1));
        if (words[0] != std::uint64_t{graph} + 1) {
            return levels;
        }
        for (std::size_t channel = 0; channel < channel_count_; ++channel) {
            const std::uint64_t word = std::span(words)[channel + 1];
            std::span(levels.peak)[channel] =
                std::bit_cast<float>(static_cast<std::uint32_t>(word));
            std::span(levels.rms)[channel] =
                std::bit_cast<float>(static_cast<std::uint32_t>(word >> rms_shift));
        }
        return levels;
    }

  private:
    struct Sum {
        float peak = 0.0F;
        double squares = 0.0;
    };
    // The published words of a bus: its graph number plus 1, then the peak
    // and the RMS of each channel.
    static constexpr std::size_t bus_words = max_channels + 1;
    static constexpr std::uint32_t rms_shift = 32;

    std::uint32_t channel_count_;
    std::uint64_t window_frames_;
    std::uint64_t frames_ = 0;
    std::array<Sum, std::size_t{data::max_buses} * max_channels> sums_{};
    std::array<std::atomic<std::uint64_t>, data::max_buses * bus_words> words_{};
    // Game thread.
    std::array<std::uint64_t, data::max_buses * bus_words> last_read_{};
    PublishedWords published_;
};

} // namespace rakit::audio
