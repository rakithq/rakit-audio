#include "core/mixer.hpp"

#include "core/command_queue.hpp"
#include "core/voice_source.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace rakit::audio {
namespace {

constexpr unsigned fraction_bits = 32;
constexpr std::uint64_t fraction_mask = (std::uint64_t{1} << fraction_bits) - 1;
// 2^-32, to change the fraction of a position to a float.
constexpr float fraction_scale = 1.0F / 4294967296.0F;

} // namespace

void Mixer::render_block(float* block, std::uint32_t frame_count) noexcept {
    Command command;
    while (commands_->pop(command)) {
        apply(command);
    }
    for (VoiceSlot& slot : voices_) {
        if (slot.voice.active) {
            mix(slot, block, frame_count);
        }
    }
}

void Mixer::apply(const Command& command) noexcept {
    VoiceSlot& slot = voices_[command.voice];
    Voice& voice = slot.voice;
    if (command.type == CommandType::start) {
        voice = Voice{};
        voice.source.start(command.source);
        // The step is the rate of the sound over the output rate: one
        // resampler for all rates, linear for now.
        voice.step = (std::uint64_t{voice.source.sample_rate()} << fraction_bits) / sample_rate_;
        voice.active = true;
        return;
    }
    if (!voice.active) {
        return;
    }
    if (command.fade_frames == 0) {
        finish(slot);
        return;
    }
    voice.fade_start = voice.gain;
    voice.fade_frames = command.fade_frames;
    voice.fade_left = command.fade_frames;
}

namespace {

// Reads decoded samples directly, with the play position in a local
// variable, so that the compiler can keep it in a register.
class DecodedCursor {
  public:
    explicit DecodedCursor(const VoiceSource& source) noexcept
        : samples_(source.decoded().samples()), frame_count_(source.decoded().frame_count()),
          position_(source.decoded_position()), stereo_(source.decoded().channel_count() == 2),
          loop_(source.loops()) {}

    [[nodiscard]] SourceState start() const noexcept {
        return position_ < frame_count_ ? SourceState::ready : SourceState::ended;
    }
    [[nodiscard]] Frame now() const noexcept { return frame(position_); }
    // After the last frame, the sound goes to 0, or to the first frame of a
    // loop.
    [[nodiscard]] Frame next() const noexcept {
        const std::size_t following = position_ + 1;
        if (following < frame_count_) {
            return frame(following);
        }
        return loop_ ? frame(0) : Frame{};
    }
    [[nodiscard]] SourceState advance(std::uint32_t frames) noexcept {
        position_ += frames;
        if (position_ >= frame_count_) {
            if (!loop_) {
                return SourceState::ended;
            }
            position_ %= frame_count_;
        }
        return SourceState::ready;
    }
    [[nodiscard]] std::size_t position() const noexcept { return position_; }

  private:
    [[nodiscard]] Frame frame(std::size_t index) const noexcept {
        if (stereo_) {
            return Frame{.left = samples_[index * 2], .right = samples_[(index * 2) + 1]};
        }
        return Frame{.left = samples_[index], .right = samples_[index]};
    }

    const float* samples_;
    std::size_t frame_count_;
    std::size_t position_;
    bool stereo_;
    bool loop_;
};

// Reads the frames of a source that decodes while it plays.
class DecodingCursor {
  public:
    explicit DecodingCursor(VoiceSource& source) noexcept : source_(&source) {}

    [[nodiscard]] SourceState start() const noexcept { return source_->resume(); }
    [[nodiscard]] Frame now() const noexcept { return source_->now(); }
    [[nodiscard]] Frame next() const noexcept { return source_->next(); }
    [[nodiscard]] SourceState advance(std::uint32_t frames) const noexcept {
        return source_->advance(frames);
    }

  private:
    VoiceSource* source_;
};

} // namespace

void Mixer::mix(VoiceSlot& slot, float* block, std::uint32_t frame_count) noexcept {
    VoiceSource& source = slot.voice.source;
    if (source.is_decoded()) {
        DecodedCursor cursor(source);
        mix_frames(slot, cursor, block, frame_count);
        source.set_decoded_position(cursor.position());
    } else {
        DecodingCursor cursor(source);
        mix_frames(slot, cursor, block, frame_count);
    }
}

template <class Cursor>
void Mixer::mix_frames(VoiceSlot& slot, Cursor& cursor, float* block,
                       std::uint32_t frame_count) noexcept {
    Voice& voice = slot.voice;
    const SourceState state = cursor.start();
    if (state == SourceState::ended) {
        // The end of the sound, also a sound with no frames.
        finish(slot);
        return;
    }
    if (state == SourceState::starved) {
        starve(slot, frame_count);
        return;
    }
    voice.starved = false;
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        if (voice.fade_frames > 0) {
            // A linear ramp that reaches 0 at the last frame of the fade.
            --voice.fade_left;
            voice.gain = voice.fade_start * static_cast<float>(voice.fade_left) /
                         static_cast<float>(voice.fade_frames);
        }
        // Linear interpolation between this frame and the next one.
        const float fraction = static_cast<float>(voice.position & fraction_mask) * fraction_scale;
        const Frame now = cursor.now();
        const Frame next = cursor.next();
        const float left = now.left + ((next.left - now.left) * fraction);
        const float right = now.right + ((next.right - now.right) * fraction);
        // Mono and stereo sounds go to front left and front right, the first
        // two channels of each output layout.
        float* out = block + (std::size_t{frame} * channel_count_);
        out[0] += left * voice.gain;
        out[1] += right * voice.gain;
        voice.position += voice.step;
        if (voice.fade_frames > 0 && voice.fade_left == 0) {
            finish(slot);
            return;
        }
        const auto whole_frames = static_cast<std::uint32_t>(voice.position >> fraction_bits);
        voice.position &= fraction_mask;
        if (whole_frames > 0) {
            // The voice finishes right after its last frame, so that the next
            // update sees the end.
            const SourceState moved = cursor.advance(whole_frames);
            if (moved == SourceState::ended) {
                finish(slot);
                return;
            }
            if (moved == SourceState::starved) {
                starve(slot, frame_count - frame - 1);
                return;
            }
        }
    }
}

void Mixer::starve(VoiceSlot& slot, std::uint32_t silent_frames) noexcept {
    Voice& voice = slot.voice;
    if (!voice.starved) {
        voice.starved = true;
        underruns_.fetch_add(1, std::memory_order_relaxed);
    }
    // A fade out goes on in the silence, so that a stop ends the voice in
    // its time also while the stream waits.
    if (voice.fade_frames > 0) {
        voice.fade_left -= std::min(voice.fade_left, silent_frames);
        voice.gain = voice.fade_start * static_cast<float>(voice.fade_left) /
                     static_cast<float>(voice.fade_frames);
        if (voice.fade_left == 0) {
            finish(slot);
        }
    }
}

void Mixer::finish(VoiceSlot& slot) noexcept {
    slot.voice.active = false;
    slot.finished.store(true, std::memory_order_release);
}

} // namespace rakit::audio
