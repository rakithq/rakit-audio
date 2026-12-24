#pragma once

#include "core/bus_value.hpp"
#include "core/debug_data.hpp"
#include "core/markers.hpp"
#include "core/music_settings.hpp"
#include "core/music_timeline.hpp"
#include "core/panner.hpp"
#include "core/spsc_queue.hpp"
#include "core/voice_source.hpp"

#include <cstdint>
#include <span>

namespace rakit::audio {

class BusGraph;

// How the voice of a new instance plays its sound.
struct VoiceStart {
    // Where the frames come from: decoded samples, a decoder or a stream.
    SourceStart source;
    // For make_real: the voice still owns the reader memory that it had when
    // it became virtual.
    bool keeps_reader = false;
    // The step of the play position for each output frame, as a 32.32
    // fixed-point number of frames of the sound.
    std::uint64_t step = 0;
    float gain = 1.0F;
    // A 3D voice mixes its sound to mono and plays it on each output channel
    // with the share `pans` of the channel.
    bool spatial = false;
    ChannelGains pans{};
    // The cutoffs of the voice filter, 0 for no filter.
    float low_pass_hz = 0.0F;
    float high_pass_hz = 0.0F;
    std::uint32_t fade_in_frames = 0;
    // For start: the voice waits for this line of the music, when music plays.
    StartAt start_at = StartAt::now;
    // False for a voice that starts virtual: it moves its position on and
    // makes no sound, until make_real.
    bool real = true;
    // For start: the game paused the instance, so the voice waits at its first
    // frame.
    bool paused = false;
    // The index of the bus of the voice in the bus graph.
    std::uint32_t bus = 0;
    // The marker points that the voice gives notifications for, and the
    // instance and the event of these notifications.
    std::span<const MarkerPoint> markers;
    std::uint64_t instance = 0;
    std::uint32_t event = 0;
};

enum class CommandType : std::uint8_t {
    // Start the sound of `start` on `voice`, which plays nothing.
    start,
    // Fade `voice` out over `fade_frames` frames, then stop it. With
    // `keeps_shorter_fade`, a fade out that ends first goes on.
    stop,
    // Let `voice` leave its loop: it plays the rest of its pass, then the
    // ending of its sound. With `exits_now`, it crosses over to the ending in
    // `cross_frames` frames of the sound, or fades out over `fade_frames`
    // frames when it has none.
    end_loop,
    // Use the buses of `graph` from now on, in place of the buses before: at
    // once, or when the output faded out for a graph with fades(). The
    // commands after it wait for that, and name the buses of `graph`.
    set_bus_graph,
    // Pause or resume the bus with the index `bus`.
    set_bus_paused,
    // Move the ducking volume of the bus with the index `bus` to
    // `ducking_gain` over `fade_frames` frames.
    set_bus_ducking,
    // Move the value `value_kind` of the bus with the index `bus` to `value`
    // over `fade_frames` frames.
    set_bus_value,
    // Move the volume of `voice` to the gain of `start`, and the shares of
    // the channels of a 3D voice to its pans, over the ramp of the mixer, and
    // play with the step and the cutoffs of `start` from now on. For another
    // bus, or a filter that comes or goes, the voice fades out over the ramp,
    // changes, and fades in.
    // Only a playing instance sends it, after its start: the commands of a
    // voice come in order, so it is for the sound that the voice plays.
    set_values,
    // Fade `voice` out over the ramp of the mixer, then let it go on with no
    // sound: it is virtual. The mixer then writes `leave_number` to the
    // "left" value of the voice, and does not use its source any more.
    make_virtual,
    // Play `voice` again at the position that it has, with the source and
    // all values of `start`. A voice that still fades out for a make_virtual
    // fades in again.
    make_real,
    // Pause or resume `voice`, apart from the pause of its bus.
    set_voice_paused,
    // Use the debug settings `debug` from now on.
    set_debug,
    // Turn the mono output on or off.
    set_mono,
    // Let the voices of the group of `section` start, all on the same frame:
    // the one that its change_at tells, in place of the group that waited for
    // its start. A second one for a group that still waits changes that frame.
    start_group,
    // End the voices of `group` when they still wait for their start. When they
    // play, the command does nothing.
    cancel_group,
    // Take the fade out and the `plays_once` of `section` for its group, when
    // that one plays.
    change_group,
};

// A change from the game thread for the mixer on the audio thread.
struct Command {
    CommandType type = CommandType::start;
    std::uint32_t voice = 0;
    // Start: the number of this start, which the mixer writes to the
    // "finished" value of the voice when the voice stops.
    std::uint32_t start_number = 0;
    // Make virtual: the number of this change.
    std::uint32_t leave_number = 0;
    VoiceStart start;
    // Start: the group that the voice waits for, or 0. Cancel group: the group.
    std::uint32_t group = 0;
    // Start group: the section of music that the voices play. Change group: the
    // group and its new values.
    SectionStart section{};
    // Stop and end loop: the frames of the fade out. Set bus ducking and set
    // bus value: the frames of the ramp.
    std::uint32_t fade_frames = 0;
    bool keeps_shorter_fade = false;
    // End loop: whether the voice leaves its loop at once, and the
    // frames of its crossfade.
    bool exits_now = false;
    std::uint32_t cross_frames = 0;
    // Set bus graph: the new graph. The audio thread owns it until it took
    // the next one (Mixer::graphs_taken()).
    BusGraph* graph = nullptr;
    // Set bus paused: the bus and its new pause. Set voice paused: the new
    // pause.
    std::uint32_t bus = 0;
    bool paused = false;
    // Set bus ducking: the new volume from the ducking rules.
    float ducking_gain = 1.0F;
    // Set bus value: the value from the snapshots or the player volume, in the
    // unit of its kind.
    BusValue value_kind = BusValue::volume;
    double value = 0.0;
    // Set debug: the new settings.
    DebugSettings debug{};
    // Set mono: true for the mono output.
    bool mono = false;
};

// The queue of commands from the game thread to the audio thread.
using CommandQueue = SpscQueue<Command>;

} // namespace rakit::audio
