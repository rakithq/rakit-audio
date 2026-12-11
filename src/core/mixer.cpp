#include "core/mixer.hpp"

#include "codec/wav.hpp"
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

// The gain of a fade out: a linear ramp that reaches 0 at the last frame of
// the fade.
void set_fade_gain(Voice& voice) noexcept {
    voice.gain = voice.fade_start * static_cast<float>(voice.fade_left) /
                 static_cast<float>(voice.fade_frames);
}

// The frame at `index` of decoded samples, interpolated to the frame after
// it by `fraction`. After the last frame, the sound goes to 0, or to the
// first frame of a loop.
template <bool Loop>
Frame interpolate(const float* samples, std::size_t index, std::size_t sound_frames, bool stereo,
                  float fraction) noexcept {
    const bool at_end = index + 1 >= sound_frames;
    const bool has_next = Loop || !at_end;
    const std::size_t next = Loop && at_end ? 0 : index + 1;
    if (stereo) {
        const float left_now = samples[index * 2];
        const float right_now = samples[(index * 2) + 1];
        const float left_next = has_next ? samples[next * 2] : 0.0F;
        const float right_next = has_next ? samples[(next * 2) + 1] : 0.0F;
        return Frame{
            .left = left_now + ((left_next - left_now) * fraction),
            .right = right_now + ((right_next - right_now) * fraction),
        };
    }
    const float now = samples[index];
    const float following = has_next ? samples[next] : 0.0F;
    const float value = now + ((following - now) * fraction);
    return Frame{.left = value, .right = value};
}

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
        if (source.loops()) {
            mix_decoded<true>(slot, block, frame_count);
        } else {
            mix_decoded<false>(slot, block, frame_count);
        }
    } else {
        DecodingCursor cursor(source);
        mix_frames(slot, cursor, block, frame_count);
    }
}

// The same mix as mix_frames(), for decoded samples that this function
// reads directly: they are the most common voice, and this form is much
// faster with GCC and Clang. `Loop` (the sound starts again at its end) is
// a template argument, so that the code for each frame of a sound with no
// loop has no extra test. The whole frames of the play position stay in
// voice.position too.
template <bool Loop>
void Mixer::mix_decoded(VoiceSlot& slot, float* block, std::uint32_t frame_count) noexcept {
    Voice& voice = slot.voice;
    const codec::DecodedSound& sound = voice.source.decoded();
    const float* samples = sound.samples();
    const std::size_t sound_frames = sound.frame_count();
    const bool stereo = sound.channel_count() == 2;
    if ((voice.position >> fraction_bits) >= sound_frames) {
        // A sound with no frames.
        finish(slot);
        return;
    }
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        const std::size_t index = voice.position >> fraction_bits;
        if (voice.fade_frames > 0) {
            --voice.fade_left;
            set_fade_gain(voice);
        }
        // Linear interpolation between this frame and the next one. After the
        // last frame, the sound goes to 0, or to the first frame of a loop.
        const float fraction = static_cast<float>(voice.position & fraction_mask) * fraction_scale;
        const auto [left, right] =
            interpolate<Loop>(samples, index, sound_frames, stereo, fraction);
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
        // The voice finishes right after its last frame, so that the next
        // update sees the end. A loop goes back by whole passes.
        const std::size_t whole = voice.position >> fraction_bits;
        if (whole >= sound_frames) {
            if constexpr (!Loop) {
                finish(slot);
                return;
            } else {
                voice.position = (std::uint64_t{whole % sound_frames} << fraction_bits) |
                                 (voice.position & fraction_mask);
            }
        }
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
    if (state == SourceState::late) {
        underrun(slot, frame_count);
        return;
    }
    voice.late = false;
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        if (voice.fade_frames > 0) {
            --voice.fade_left;
            set_fade_gain(voice);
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
            if (moved == SourceState::late) {
                underrun(slot, frame_count - frame - 1);
                return;
            }
        }
    }
}

void Mixer::underrun(VoiceSlot& slot, std::uint32_t silent_frames) noexcept {
    Voice& voice = slot.voice;
    if (!voice.late) {
        voice.late = true;
        underruns_.fetch_add(1, std::memory_order_relaxed);
    }
    // A fade out goes on in the silence, so that a stop ends the voice in
    // its time also while the stream waits.
    if (voice.fade_frames > 0) {
        voice.fade_left -= std::min(voice.fade_left, silent_frames);
        set_fade_gain(voice);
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
