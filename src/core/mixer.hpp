#pragma once

#include "codec/wav.hpp"
#include "codec/wav_markers.hpp"
#include "core/beat_clock.hpp"
#include "core/bus_graph.hpp"
#include "core/command_queue.hpp"
#include "core/debug_data.hpp"
#include "core/effects.hpp"
#include "core/markers.hpp"
#include "core/mix_loops.hpp"
#include "core/mono_mix.hpp"
#include "core/music_settings.hpp"
#include "core/music_timeline.hpp"
#include "core/panner.hpp"
#include "core/voice_source.hpp"
#include "rakit_audio.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

namespace rakit::audio {

// How a voice plays (docs/adr/0016-virtual-voices.md).
enum class Presence : std::uint8_t {
    // It makes a sound.
    real,
    // It is about to become virtual, on a bus that fades out for a pause:
    // the fade of the bus is enough.
    leaving,
    // It fades out, then it is virtual.
    fading,
    // It moves its position on and makes no sound.
    is_virtual,
};

// The state of one voice. Only the audio thread reads or writes it.
struct Voice {
    // The decoded samples of the voice, or null for a voice that decodes
    // while it plays or that left its loop: `source` then gives its frames.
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
    // The volume of a change between real and virtual and of a move, in
    // frames of the ramp of the mixer: all of them for the full volume.
    std::uint32_t presence_level = 0;
    // The volume of the voice for its own pause, in frames of the ramp of the
    // mixer: all of them when it plays, 0 when it makes no sound.
    std::uint32_t pause_level = 0;
    // The number of the last make_virtual command.
    std::uint32_t leave_number = 0;
    // The volume of the fades, from 0 to 1, and a straight ramp of it: the
    // value at the start and at the end, the length and the frames left.
    float fade = 1.0F;
    float ramp_start = 1.0F;
    float ramp_end = 1.0F;
    std::uint32_t ramp_frames = 0;
    std::uint32_t ramp_left = 0;
    // The voice stops at the end of its ramp.
    bool stopping = false;
    // The voice started while its bus was paused, or it was paused before its
    // first frame: it waits there for the resume, also while the bus ramps
    // out.
    bool waits = false;
    // The voice waits for the start of its group, or for its line of the music.
    bool held = false;
    StartAt start_at = StartAt::now;
    // The group of voices that start together and stay together, or 0: the
    // layers of a section of music. A late stream block does not hold back
    // the position of such a voice.
    std::uint32_t group = 0;
    // The game paused this voice itself, apart from its bus.
    bool paused = false;
    bool loop = false;
    // The voice leaves its loop when it plays its next frame, as the last
    // end_loop command told.
    bool leaves_loop = false;
    bool exits_now = false;
    // The next section of the music starts at the end of this pass, and the
    // sound has no ending (SoundFrames::holds_end).
    bool holds_end = false;
    bool active = false;
    Presence presence = Presence::real;
    // A stream block was late in the last block of the mix.
    bool late = false;
    // The voice fades out for the values of VoiceSlot::move, then takes them
    // and fades in.
    bool moves = false;
    std::uint32_t start_number = 0;
    // The index of the bus of the voice in the bus graph.
    std::uint32_t bus = 0;
    // Next, so that the fields that the mix uses for each frame are near the
    // start of the slot.
    VoiceSource source;
    // The marker points of the sound, the index of the next one and its
    // frame (no_marker when there is none).
    std::span<const MarkerPoint> markers;
    // The same with the points of the ending, which a loop does not reach.
    std::span<const MarkerPoint> all_markers;
    std::uint32_t next_marker = 0;
    std::uint64_t next_marker_frame = no_marker;
    // The index of the first marker point of a later pass of a loop.
    std::uint32_t loop_marker = 0;
    // The voice starts inside a region, whose start it must still give.
    bool enters_regions = false;
    // The jump of the loop goes into or out of a region.
    bool jumps_regions = false;
    // The frame after the last one of a pass: the end of the sound, or where a
    // loop goes back to loop_start. unknown_length for a Vorbis stream that
    // plays the whole file.
    std::uint64_t sound_frames = 0;
    std::uint64_t loop_start = 0;
    // The frames of the whole sound, or unknown_length.
    std::uint64_t frame_count = 0;
    // The sound has frames after the end of its loop.
    bool has_ending = false;
    // The lengths of an exit with exits_now: the crossfade in frames of the
    // sound, and the fade out of a sound with no ending.
    std::uint32_t cross_frames = 0;
    std::uint32_t exit_fade_frames = 0;
    // The frame where the voice started.
    std::uint64_t first_frame = 0;
    // The passes of a loop that ended since the markers were last sent.
    std::uint32_t marker_passes = 0;
    // A pass of the loop ended before this one.
    bool later_pass = false;
    // The voice is virtual and did not move since it played: its source and
    // its filter can go on from where they are.
    bool in_place = false;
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

// The values that a voice takes when it makes no sound: a change of them
// would click.
struct VoiceMove {
    float gain = 1.0F;
    ChannelGains pans{};
    float low_pass_hz = 0.0F;
    float high_pass_hz = 0.0F;
    std::uint32_t bus = 0;
};

// The voice of one instance, and the values that both threads use. The
// numbers are in place of flags, so that a late value of an earlier start or
// change cannot count for a later one.
struct VoiceSlot {
    Voice voice;
    // The next values of the voice while Voice::moves is true.
    VoiceMove move;
    // The audio thread sets it to the start number of the voice when the
    // voice stops.
    std::atomic<std::uint32_t> finished{0};
    // The audio thread sets it to the number of a make_virtual command when
    // the voice became virtual. After it, the voice no longer uses its
    // reader memory, so the game thread can give it to another voice.
    std::atomic<std::uint32_t> left{0};
    // The audio thread sets it to the start number of a voice that waited for a
    // line of the music (VoiceStart::start_at) when the voice starts.
    std::atomic<std::uint32_t> released{0};
    // The step of the voice while it is virtual. The game thread writes it
    // with no command, so that the pitch of many virtual voices can change
    // at each update without filling the queue.
    std::atomic<std::uint64_t> virtual_step{0};
    // The play position of the voice, as Voice::position: the start position
    // from the start command of its instance (the game thread sets it), then
    // the position after each block.
    std::atomic<std::uint64_t> play_position{0};
};

static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

// The mixer: plays voices into the buses and the output on the audio
// thread.
class Mixer {
  public:
    // `ramp_frames` is the length of the bus ramps and of the voice value
    // ramps, 1 or more, and `mono_ramp_frames` the one of the change to the
    // mono output, 1 or more. `clock` can have no function. `markers` is null
    // when the voices give no marker notifications. The mixer uses `loops` for
    // its whole life.
    Mixer(const MixLoops& loops, std::span<VoiceSlot> voices, CommandQueue& commands,
          MarkerQueue* markers, std::uint32_t channel_count, std::uint32_t sample_rate,
          std::uint32_t ramp_frames, std::uint32_t mono_ramp_frames,
          const rkau_clock& clock) noexcept
        : loops_(&loops), voices_(voices), commands_(&commands), markers_(markers),
          channel_count_(channel_count), sample_rate_(sample_rate), ramp_frames_(ramp_frames),
          output_level_(ramp_frames), mono_(mono_ramp_frames),
          timer_(sample_rate, debug_window_frames(sample_rate)), beat_clock_(clock, sample_rate),
          default_graph_(std::span(&default_master_, 1), {}, nullptr, channel_count, ramp_frames),
          graph_(&default_graph_) {}
    ~Mixer() = default;
    // The default graph points to a member.
    Mixer(const Mixer&) = delete;
    Mixer& operator=(const Mixer&) = delete;
    Mixer(Mixer&&) = delete;
    Mixer& operator=(Mixer&&) = delete;

    // The host asks for `frame_count` frames, 1 or more: the next blocks.
    void start_call(std::uint32_t frame_count) noexcept {
        timer_.start();
        beat_clock_.start_call(frame_count);
    }
    // The last block of the call is done.
    void finish_call(std::uint32_t frame_count) noexcept {
        beat_clock_.finish_call(graph_->delay_frames());
        timer_.finish(frame_count);
    }

    // Applies the commands that came, then mixes all voices through the
    // buses into `block`, which has `frame_count` frames of silence, at most
    // block_frames.
    void render_block(float* block, std::uint32_t frame_count) noexcept;

    // The times that a stream had no data in time, since the context was
    // made. Any thread can read it.
    [[nodiscard]] std::uint64_t stream_underruns() const noexcept {
        return underruns_.load(std::memory_order_relaxed);
    }

    // The markers that the full marker queue dropped, since the context was
    // made. Any thread can read it.
    [[nodiscard]] std::uint64_t dropped_markers() const noexcept {
        return dropped_markers_.load(std::memory_order_relaxed);
    }

    // The state of the music after the last block. Any thread can read it.
    [[nodiscard]] MusicState music_state() const noexcept {
        const std::uint64_t state = music_state_.load(std::memory_order_acquire);
        return {
            .started = static_cast<std::uint32_t>(state >> music_state_shift),
            .plays = (state & music_plays) != 0,
            .followed_end = (state & music_followed_end) != 0,
        };
    }

    // The render times and the beat, for the game thread.
    [[nodiscard]] const RenderTimer& timer() const noexcept { return timer_; }
    [[nodiscard]] const BeatClock& beat_clock() const noexcept { return beat_clock_; }

    // The bus graphs that the mixer took from set_bus_graph commands, since
    // the context was made. Any thread can read it. The mixer does not use the
    // graph before the last one that it took any more.
    [[nodiscard]] std::uint32_t graphs_taken() const noexcept {
        return graphs_taken_.load(std::memory_order_acquire);
    }

  private:
    void apply(const Command& command) noexcept;
    // Uses the buses of `graph` from now on, with the state of the buses of
    // now, and moves the voices to them.
    void take_graph(BusGraph& graph) noexcept;
    // Fades the output out while a graph waits for it, and else in.
    void fade_output(float* block, std::uint32_t frame_count) noexcept;
    // The commands of one voice.
    void start(VoiceSlot& slot, const Command& command) noexcept;
    void stop(VoiceSlot& slot, const Command& command) noexcept;
    void set_values(VoiceSlot& slot, const VoiceStart& values) const noexcept;
    void make_real(VoiceSlot& slot, const VoiceStart& values) noexcept;
    // Gives a voice that makes no sound now the values of its move, so that
    // it fades in with them.
    void finish_move(VoiceSlot& slot) const noexcept;
    void set_paused(Voice& voice, bool paused) const noexcept;
    // Sets the frames that `voice` plays in this block in `target`, and the
    // volume of its own pause for them, and moves the ramp of that pause on.
    void step_pause(Voice& voice, VoiceTarget& target) const noexcept;
    // True when `voice` made no sound at the end of the last block for a pause
    // of its own or of its bus.
    [[nodiscard]] bool is_stopped(const Voice& voice) const noexcept {
        return voice.waits || voice.pause_level == 0 || graph_->is_stopped(voice.bus);
    }
    // Lets a voice leave its loop, before it plays its next frame. It ends a
    // virtual voice that has no ending to go to.
    void leave_loop(VoiceSlot& slot) noexcept;
    // Starts a fade out of `frames` frames, 1 or more, which ends the voice.
    static void fade_out(Voice& voice, std::uint32_t frames) noexcept;
    // Plays the block of an active voice, or moves a virtual one on.
    void play(VoiceSlot& slot) noexcept;
    // Moves a virtual voice `frames` frames on, as if it played them.
    void move_virtual(VoiceSlot& slot, std::uint32_t frames) noexcept;
    // Makes a voice that faded out virtual. One that fades out for a stop
    // too ends.
    void leave(VoiceSlot& slot) noexcept;
    // Sets the marker points that `voice` gives from its start on, from the
    // points of its sound.
    static void start_markers(Voice& voice, bool loop_is_cut) noexcept;
    // Sends one marker to the marker queue.
    void send_marker(const Voice& voice, const codec::WavMarker* marker, bool end) noexcept;
    // Sends the start or the end of each region for which `reached(start,
    // end)` is true.
    template <class Reached>
    void send_regions(const Voice& voice, bool end, const Reached& reached) noexcept;
    // Sends the ends of the regions that the jump of the loop leaves, then the
    // starts of the ones that it goes into.
    void send_jump(const Voice& voice) noexcept;
    // Moves the markers of a voice that goes from its frame to its ending at
    // `ending`: the ones between the two do not fire. The regions that it
    // leaves end, and the ones that it goes into start.
    void skip_markers(Voice& voice, std::uint64_t ending) noexcept;
    // Makes the marker point with the index `index` the next one.
    static void set_next_marker(Voice& voice, std::size_t index) noexcept;
    // Sends each marker point of `voice` up to `frame` to the marker queue.
    void reach_markers(Voice& voice, std::uint64_t frame) noexcept;
    // Sends the marker points that `voice` reached: the rest of each pass
    // that ended, then the points up to the play position.
    void send_markers(Voice& voice) noexcept;
    void mix(VoiceSlot& slot, const VoiceTarget& target) noexcept;
    // Clears the work buffer for the frames of `target` with `stride` samples
    // each. Gives `target` with the work buffer in place of its own one.
    [[nodiscard]] VoiceTarget work_target(const VoiceTarget& target, std::size_t stride) noexcept;
    // Mixes a voice with a mono sound: into the work buffer, through its
    // filter, then into the bus.
    void mix_mono(VoiceSlot& slot, const VoiceTarget& target) noexcept;
    // The same for a voice with a stereo sound and a filter.
    void mix_filtered(VoiceSlot& slot, const VoiceTarget& target) noexcept;
    // Mixes a 3D voice: into the work buffer, through its filter, then to
    // mono and into each channel of the bus with its share.
    void mix_spatial(VoiceSlot& slot, const VoiceTarget& target) noexcept;
    // Adds the mono samples in the work buffer to each of the `Channels`
    // channels of `target` with the shares of `voice`. The ramp of the shares
    // moves on in all frames of the block, also in the silence of a late
    // stream.
    template <std::uint32_t Channels>
    void pan_frames(Voice& voice, const VoiceTarget& target) noexcept;
    // Sets the shares of the channels of `voice` to the point of their ramp
    // where pans_left frames are left.
    void ramp_pans(Voice& voice) const noexcept;
    // Mixes a voice into `target`, whose frames have `stride` samples: 1 for a
    // mono sound, 2 or more for a stereo sound.
    void mix_unfiltered(VoiceSlot& slot, const VoiceTarget& target, std::size_t stride) noexcept;
    // Ramps is true when ramp_gain() gives the gain of each frame.
    template <std::uint32_t Channels, bool Ramps>
    void mix_channels(VoiceSlot& slot, VoiceTarget target, std::size_t stride) noexcept;
    // Mixes a voice that decodes while it plays, from its voice source.
    template <std::uint32_t Channels, bool Ramps>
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
    template <std::uint32_t Channels, bool Ramps>
    std::uint32_t mix_source_part(Voice& voice, const VoiceTarget& target, std::size_t stride,
                                  const SourcePart& part) noexcept;
    // Writes `count` frames of a mono sound to `target` from its frame `first`
    // on: `samples` at `position`, as MixLoops::resample, with the gain of the
    // voice.
    template <bool Ramps>
    void mix_mono_run(Voice& voice, const VoiceTarget& target, const float* samples,
                      std::uint64_t position, std::uint32_t first, std::uint32_t count) noexcept;
    // The play position of `voice` in its pass, in frames with a fraction
    // of position_fraction_bits.
    [[nodiscard]] static std::uint64_t play_position(const Voice& voice) noexcept;
    // Moves the position of a voice of decoded samples back to the loop start,
    // by whole passes, when a loop reached its end. Gives true when it moved.
    static bool wrap_position(Voice& voice) noexcept;
    // Moves the play position in the sound `frames` frames on, over the end
    // of each pass of a loop.
    static void move_frame(Voice& voice, std::uint64_t frames) noexcept;
    // Whether the presence of `voice` or a pause volume of `target` ramps in
    // the block.
    [[nodiscard]] bool fades(const Voice& voice, const VoiceTarget& target) const noexcept {
        return target.pause_step != 0.0F || target.voice_pause_step != 0.0F ||
               voice.presence == Presence::fading || voice.moves ||
               voice.presence_level < ramp_frames_;
    }
    // The presence of `voice` times the pause volumes of `target` at `frame` of
    // a block in which one of them ramps. It moves the presence on.
    float ramp_fades(Voice& voice, const VoiceTarget& target, std::uint32_t frame) const noexcept;
    // The gain of `voice` at `frame` of a block in which it ramps, with the
    // fades of ramp_fades() for a voice with no filter. It moves the ramps of
    // the voice on.
    float ramp_gain(Voice& voice, const VoiceTarget& target, std::uint32_t frame) const noexcept;
    // The gain of `voice` at `frame` of a block with its fades: the one of
    // ramp_gain() when Ramps is true. It moves all ramps on.
    template <bool Ramps>
    float next_gain(Voice& voice, const VoiceTarget& target, std::uint32_t frame) const noexcept;
    // Filters the block of `voice` in the work buffer when its filter is on,
    // and then applies the fades of ramp_fades(): a filter still gives sound
    // after its input is silent, so a fade before it would end with a click.
    // The frames have `stride` samples, 1 or 2.
    void filter_work(Voice& voice, const VoiceTarget& target, std::size_t stride) noexcept;
    // A part of a block that no change of the music cuts.
    struct MusicPart {
        std::uint32_t frames = 0;
        // The frames that the music plays in it: fewer while its bus pauses.
        std::uint32_t music_frames = 0;
        // The music changes after it, and leaves its section at the end.
        bool changes = false;
        bool at_end = false;
    };
    // Makes a change of the music that comes now, and gives the next part of a
    // block that has `frame_count` more frames.
    [[nodiscard]] MusicPart next_part(std::uint32_t frame_count) noexcept;
    // Lets each voice go that waits for a line of the music that comes now. Gives
    // the frames up to the line that comes next, when it comes in less than
    // `music_frames` frames, and else this number. The music plays
    // `music_frames` frames.
    std::uint32_t start_accents(std::uint32_t music_frames) noexcept;
    // Mixes the voices through the buses into `block`.
    void render_part(float* block, std::uint32_t frame_count) noexcept;
    // Tells the game thread what the music does now.
    void publish_music() noexcept;
    // Goes from the section that plays to the one that waits, or ends the
    // music.
    void change_music(bool at_end) noexcept;
    // An active voice of the music group `group`, or null.
    [[nodiscard]] const Voice* voice_of(std::uint32_t group) const noexcept;
    // Lets the group of `section` wait for its start. A group that waits
    // already takes the new values of `section`.
    void start_group(const SectionStart& section) noexcept;
    // Takes the music group `group` back when it waits for its start, and ends
    // its voices.
    void cancel_music(std::uint32_t group) noexcept;
    // Lets a voice of the music play from `position` on, a 32.32 fixed-point
    // number of frames of its sound.
    static void release(Voice& voice, std::uint64_t position) noexcept;
    // Does for the frames in source_buffer_ what SoundFrames::holds_end does.
    void hold_end(const Voice& voice, std::uint32_t frames) noexcept;
    // Fades a voice out, and then ends it. With `keeps_shorter`, a fade out that
    // ends first goes on.
    void stop_voice(VoiceSlot& slot, std::uint32_t fade_frames, bool keeps_shorter) noexcept;
    // Counts an underrun once for each time that a stream voice has no data. A
    // damaged part of a file is data.
    void underrun(Voice& voice, const SourceRead& read) noexcept;
    // True when a voice of a group, whose stream had a long delay, made
    // `reads` reads in this block of `frames` frames that only move it on. The
    // limit keeps the render call short.
    [[nodiscard]] static bool moved_enough(const Voice& voice, std::uint32_t reads,
                                           std::uint32_t frames) noexcept;
    // Moves the fades of a voice over the `silent_frames` that it does not
    // play, and the play position of a voice of a group.
    void skip_frames(VoiceSlot& slot, std::uint32_t silent_frames) noexcept;
    // Ends a voice that decodes while it plays, at the end of its source.
    void end_source(VoiceSlot& slot) noexcept;
    // Ends the voice, after its markers.
    void finish(VoiceSlot& slot) noexcept;

    const MixLoops* loops_;
    std::span<VoiceSlot> voices_;
    CommandQueue* commands_;
    MarkerQueue* markers_;
    std::uint32_t channel_count_;
    std::uint32_t sample_rate_;
    // The length of the value ramps of the voices.
    std::uint32_t ramp_frames_;
    // The volume of the output for a change of the graph, in frames of the
    // ramp: all of them for the full volume.
    std::uint32_t output_level_;
    // The frames that the output stays silent before it fades in.
    std::uint32_t silent_frames_ = 0;
    // Here and not in a graph, so that a new mix does not change it.
    MonoMix mono_;
    // The block of a voice on its way through its filter and its pans, with 1 or
    // 2 channels.
    std::array<float, std::size_t{block_frames} * 2> work_buffer_{};
    // The frames of the voice that decodes now.
    SourceBuffer source_buffer_;
    RenderTimer timer_;
    BeatClock beat_clock_;
    // The meter of the bus levels, or null when they are off.
    BusMeter* meter_ = nullptr;
    // The sections of the music, and their state for the game thread
    // (MusicState) in one number.
    MusicTimeline music_;
    static constexpr unsigned music_state_shift = 32;
    static constexpr std::uint64_t music_plays = 1;
    static constexpr std::uint64_t music_followed_end = 2;
    std::uint32_t started_group_ = 0;
    bool followed_end_ = false;
    std::atomic<std::uint64_t> music_state_{0};
    std::atomic<std::uint64_t> underruns_{0};
    std::atomic<std::uint64_t> dropped_markers_{0};
    // The buses before a mix loads: only the master bus, with no effects.
    BusState default_master_;
    BusGraph default_graph_;
    BusGraph* graph_;
    // A graph that waits until the output is silent. No command applies until
    // then, as the later ones are for this graph.
    BusGraph* next_graph_ = nullptr;
    std::atomic<std::uint32_t> graphs_taken_{0};
};

} // namespace rakit::audio
