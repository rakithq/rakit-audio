#pragma once

#include "codec/wav.hpp"
#include "core/bus_graph.hpp"
#include "core/command_queue.hpp"
#include "core/effects.hpp"
#include "core/markers.hpp"
#include "core/panner.hpp"
#include "core/voice_source.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

// The state of one voice. Only the audio thread reads or writes it.
struct Voice {
    // The decoded samples of the voice, or null for a voice that decodes
    // while it plays: `source` then gives its frames.
    const codec::DecodedSound* sound = nullptr;
    // The play position in frames of the sound, as a 32.32 fixed-point
    // number, and the step for each output frame.
    std::uint64_t position = 0;
    std::uint64_t step = 0;
    float gain = 1.0F;
    // A straight ramp of the gain to a new value: the value at the start and
    // at the end, and the frames left of the ramp length of the mixer.
    float gain_start = 1.0F;
    float gain_end = 1.0F;
    std::uint32_t gain_left = 0;
    // The volume of the fades, from 0 to 1, and a straight ramp of it: the
    // value at the start and at the end, the length and the frames left.
    float fade = 1.0F;
    float ramp_start = 1.0F;
    float ramp_end = 1.0F;
    std::uint32_t ramp_frames = 0;
    std::uint32_t ramp_left = 0;
    // The voice stops at the end of its ramp.
    bool stopping = false;
    // The voice started while its bus was paused: it waits at its first
    // frame for the resume, also while the bus ramps out.
    bool waits = false;
    bool loop = false;
    bool active = false;
    // A stream block was late in the last block of the mix.
    bool late = false;
    std::uint32_t start_number = 0;
    // The index of the bus of the voice in the bus graph.
    std::uint32_t bus = 0;
    // Next, so that the fields that the mix uses for each frame are near the
    // start of the slot.
    VoiceSource source;
    // The marker points of the sound, the index of the next one and its
    // frame (no_marker when there is none).
    std::span<const MarkerPoint> markers;
    std::uint32_t next_marker = 0;
    std::uint64_t next_marker_frame = no_marker;
    // The frames of one pass of the sound: the end, where a loop goes back.
    // unknown_length for a Vorbis stream.
    std::uint64_t sound_frames = 0;
    // The passes of a loop that ended since the markers were last sent.
    std::uint32_t marker_passes = 0;
    // The voice mixed a block: before that, it reached no marker, also not
    // the ones at frame 0.
    bool played = false;
    // The frame at the play position of a voice that decodes while it plays,
    // in its pass.
    std::uint64_t frame = 0;
    // The instance and the event of the marker notifications.
    std::uint64_t instance = 0;
    std::uint32_t event = 0;
    // The filters of the curves of the event, last: most voices have none.
    VoiceFilter filter;
    // A 3D voice mixes its sound to mono and plays it on each output channel
    // with the share `pans` of the channel. The shares move in a straight
    // ramp: the values at the start and at the end, and the frames left of
    // the ramp length of the mixer.
    bool spatial = false;
    ChannelGains pans{};
    ChannelGains pans_start{};
    ChannelGains pans_end{};
    std::uint32_t pans_left = 0;

    // The frames that a voice that decodes while it plays must still move
    // on: a late stream block, or a large step, held them back.
    std::uint32_t behind = 0;

    static constexpr std::uint64_t no_marker = ~std::uint64_t{0};
    static constexpr std::uint64_t unknown_length = ~std::uint64_t{0};
};

// One voice and its "finished" value, which the audio thread sets to the
// start number of the voice when the voice stops, and the game thread reads.
// A number in place of a flag lets the game thread give a voice that plays
// to a new instance: a stop of the old sound cannot end the new instance.
struct VoiceSlot {
    Voice voice;
    std::atomic<std::uint32_t> finished{0};
    // The start number of the last start command that the mixer applied.
    // After it, the voice no longer uses the decoder or the stream of an
    // earlier start, so the game thread can give them to another play.
    std::atomic<std::uint32_t> applied{0};
};

static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

// The mixer: plays voices into the buses and the output on the audio
// thread.
class Mixer {
  public:
    // `ramp_frames` is the length of the bus ramps and of the voice value
    // ramps, 1 or more. `markers` is null when the voices give no marker
    // notifications.
    Mixer(std::span<VoiceSlot> voices, CommandQueue& commands, MarkerQueue* markers,
          std::uint32_t channel_count, std::uint32_t sample_rate,
          std::uint32_t ramp_frames) noexcept
        : voices_(voices), commands_(&commands), markers_(markers), channel_count_(channel_count),
          sample_rate_(sample_rate), ramp_frames_(ramp_frames),
          default_graph_(std::span(&default_master_, 1), {}, nullptr, channel_count, ramp_frames),
          graph_(&default_graph_) {}
    ~Mixer() = default;
    // The default graph points to a member.
    Mixer(const Mixer&) = delete;
    Mixer& operator=(const Mixer&) = delete;
    Mixer(Mixer&&) = delete;
    Mixer& operator=(Mixer&&) = delete;

    // Applies the commands that came, then mixes all voices through the
    // buses into `block`, which has `frame_count` frames of silence, at most
    // block_frames.
    void render_block(float* block, std::uint32_t frame_count) noexcept;

    // The times that a stream had no data in time, since the context was
    // made. Any thread can read it. There is no debug interface yet, so only
    // tests read it.
    [[nodiscard]] std::uint32_t stream_underruns() const noexcept {
        return underruns_.load(std::memory_order_relaxed);
    }

    // The markers that the full marker queue dropped, since the context was
    // made. Any thread can read it. There is no debug interface yet, so only
    // tests read it.
    [[nodiscard]] std::uint32_t dropped_markers() const noexcept {
        return dropped_markers_.load(std::memory_order_relaxed);
    }

  private:
    void apply(const Command& command) noexcept;
    // Sends each marker point of `voice` up to `frame` to the marker queue.
    void reach_markers(Voice& voice, std::uint64_t frame) noexcept;
    // Sends the marker points that `voice` reached: the rest of each pass
    // that ended, then the points up to the play position.
    void send_markers(Voice& voice) noexcept;
    void mix(VoiceSlot& slot, const VoiceTarget& target) noexcept;
    // Mixes a voice with a filter: into the work buffer, then through the
    // filter into the bus.
    void mix_filtered(VoiceSlot& slot, const VoiceTarget& target) noexcept;
    // Mixes a 3D voice: into the work buffer, through its filter, then to
    // mono and into each channel of the bus with its share.
    void mix_spatial(VoiceSlot& slot, const VoiceTarget& target) noexcept;
    // Adds the mono mix of the two channels of `samples` (one block) to each
    // of the `Channels` channels of `target` with the shares of `voice`. The
    // ramp of the shares moves on in all frames of the block, also in the
    // silence of a late stream.
    template <std::uint32_t Channels>
    void pan_frames(Voice& voice, std::span<const float> samples, const VoiceTarget& target,
                    bool mono) noexcept;
    // Sets the shares of the channels of `voice` to the point of their ramp
    // where pans_left frames are left.
    void ramp_pans(Voice& voice) const noexcept;
    // Mixes a voice into `target`, whose frames have `stride` samples.
    void mix_unfiltered(VoiceSlot& slot, const VoiceTarget& target, std::size_t stride) noexcept;
    // Ramp is true when the pause of the bus or the gain of the voice ramps
    // in the block.
    template <std::uint32_t Channels, bool Ramp>
    void mix_channels(VoiceSlot& slot, VoiceTarget target, std::size_t stride) noexcept;
    // Mixes a voice that decodes while it plays, from its voice source.
    template <std::uint32_t Channels, bool Ramp>
    void mix_source(VoiceSlot& slot, const VoiceTarget& target, std::size_t stride) noexcept;
    // A part of a block that a voice mixes from the source buffer: the
    // frames of the block from `first` to `end`, where the first one plays
    // at `position`, counted from the frame after the first one in the
    // buffer.
    struct SourcePart {
        std::uint32_t first = 0;
        std::uint32_t end = 0;
        std::uint64_t position = 0;
    };
    // Mixes `part`. Gives the count of the frames that it mixed: fewer than
    // the part has when the voice reached the end of its stop.
    template <std::uint32_t Channels, bool Ramp>
    std::uint32_t mix_source_part(Voice& voice, const VoiceTarget& target, std::size_t stride,
                                  const SourcePart& part) noexcept;
    // Moves the play position in the sound `frames` frames on, over the end
    // of each pass of a loop.
    static void move_frame(Voice& voice, std::uint64_t frames) noexcept;
    // The gain of `voice` times the pause volume of `target` at `frame` of a
    // block in which one of them ramps. It moves the gain ramp on.
    float ramp_gain(Voice& voice, const VoiceTarget& target, std::uint32_t frame) const noexcept;
    // Counts an underrun once for each time that a stream voice has no data,
    // and moves its fades over the `silent_frames` that it does not play.
    void underrun(VoiceSlot& slot, std::uint32_t silent_frames) noexcept;
    // Ends a voice that decodes while it plays, at the end of its source.
    void end_source(VoiceSlot& slot) noexcept;
    // Ends the voice, after its markers.
    void finish(VoiceSlot& slot) noexcept;

    std::span<VoiceSlot> voices_;
    CommandQueue* commands_;
    MarkerQueue* markers_;
    std::uint32_t channel_count_;
    std::uint32_t sample_rate_;
    // The length of the value ramps of the voices.
    std::uint32_t ramp_frames_;
    // The work buffer of a voice with a filter: one block of 2 channels.
    std::array<float, std::size_t{block_frames} * 2> filter_buffer_{};
    // The frames of the voice that decodes now.
    SourceBuffer source_buffer_;
    std::atomic<std::uint32_t> underruns_{0};
    std::atomic<std::uint32_t> dropped_markers_{0};
    // The buses before a mix loads: only the master bus, with no effects.
    BusState default_master_;
    BusGraph default_graph_;
    BusGraph* graph_;
};

} // namespace rakit::audio
