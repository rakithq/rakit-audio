// The voice source: where a voice gets its frames from. The mixer reads
// decoded samples directly, until their loop ends; each other voice pulls its
// frames in order from a voice source: decoded samples, a Vorbis, MP3 or IMA
// ADPCM file in memory (compressed) or a stream ring.
#pragma once

#include "codec/ima_adpcm.hpp"
#include "codec/mp3_file.hpp"
#include "codec/mp3_stream.hpp"
#include "codec/vorbis.hpp"
#include "codec/vorbis_file.hpp"
#include "codec/wav.hpp"
#include "core/loop_points.hpp"
#include "core/markers.hpp"
#include "core/plugins.hpp"
#include "core/ring_cursor.hpp"
#include "core/stream_ending.hpp"
#include "core/stream_places.hpp"
#include "core/stream_ring.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace rakit::audio {

enum class SourceKind : std::uint8_t {
    // Samples in memory: the decoded mode, and WAV files in the compressed
    // mode.
    decoded,
    // A Vorbis file in memory that decodes while it plays.
    vorbis,
    // A file that comes in blocks from the host.
    stream,
    // An IMA ADPCM WAV file in memory that decodes while it plays.
    ima,
    // A file in memory that a decoder plug-in decodes while it plays.
    plugin,
    // An MP3 file in memory that decodes while it plays.
    mp3,
};

// True for a kind whose real voices need a decoder slot.
[[nodiscard]] constexpr bool needs_decoder(SourceKind kind) noexcept {
    return kind == SourceKind::vorbis || kind == SourceKind::plugin || kind == SourceKind::mp3;
}

// The samples of an IMA ADPCM WAV file in memory.
struct ImaSound {
    codec::WavFormat format;
    // The bytes of the data chunk: whole blocks, and a part of a block at
    // the end.
    std::string_view samples;
    std::uint64_t frame_count = 0;
};

// A file in memory of a decoder plug-in.
struct PluginSound {
    const DecoderType* type = nullptr;
    rkau_decoder_info info{};
    // The encoded audio.
    std::string_view data;
};

struct VorbisLength;

// What a loaded sound gives to a play: its kind and where its data is. The
// event store keeps one for each sound, at an address that does not change.
struct SoundData {
    SourceKind kind = SourceKind::decoded;
    // For decoded.
    const codec::DecodedSound* decoded = nullptr;
    // For vorbis.
    const codec::VorbisFile* vorbis = nullptr;
    // The path of the file, for the host stream interface and the debug tools.
    std::string_view path;
    // For ima.
    ImaSound ima;
    // For plugin.
    const PluginSound* plugin = nullptr;
    // For mp3.
    const codec::Mp3File* mp3 = nullptr;
    // The marker points of the sound.
    std::span<const MarkerPoint> markers;
    // The loop points of the sound file. A stream reads them when it opens.
    LoopPoints loop;
    // For stream: the endings of its loops.
    StreamEnding* endings = nullptr;
    // For stream: the places of its MP3 frames, or null for a sound with no loop.
    StreamPlaces* places = nullptr;
    // For stream: what the plays know about the length of its Ogg Vorbis file.
    VorbisLength* vorbis_length = nullptr;
};

// What the game thread gives to the audio thread to start a voice.
struct SourceStart {
    SourceKind kind = SourceKind::decoded;
    const codec::DecodedSound* decoded = nullptr;
    // For vorbis and mp3: the file, and the memory of its reader. For plugin:
    // the memory of the voice, empty for a virtual voice.
    const codec::VorbisFile* vorbis = nullptr;
    const codec::Mp3File* mp3 = nullptr;
    std::span<std::byte> reader_memory;
    // For plugin: the sound, which does not move while it plays.
    const PluginSound* plugin = nullptr;
    // For stream: the stream, ready to play.
    StreamSlot* stream = nullptr;
    // For ima: the sound, which does not move while it plays.
    const ImaSound* ima = nullptr;
    // The frame where the voice starts.
    std::uint64_t first_frame = 0;
    // The frame after the last one of a pass, or 0 when it is not known: the
    // end of the sound, or of its loop.
    std::uint64_t pass_end = 0;
    // For a loop: the frame that it goes back to, and its end when that comes
    // before the end of the sound, else 0.
    std::uint64_t loop_start = 0;
    std::uint64_t loop_end = 0;
    // The frames of the whole sound, or 0 when they are not known.
    std::uint64_t frame_count = 0;
    // False also for a play of a loop that starts in the ending of its sound.
    bool loop = false;
    // The sound can end before the loop end: silence follows it up to there.
    bool pads = false;
};

// The sample rate of the frames of a source.
[[nodiscard]] inline std::uint32_t sample_rate_of(const SourceStart& source) noexcept {
    switch (source.kind) {
    case SourceKind::decoded:
        return source.decoded->sample_rate();
    case SourceKind::vorbis:
        return source.vorbis->sample_rate();
    case SourceKind::stream:
        return source.stream->sample_rate;
    case SourceKind::ima:
        return source.ima->format.sample_rate;
    case SourceKind::plugin:
        return source.plugin->info.sample_rate;
    case SourceKind::mp3:
        return source.mp3->sample_rate();
    }
    return 0;
}

// The frames of one pass of the sound of `source`: 0 for a Vorbis stream,
// whose length only its end tells, and for an MP3 stream or a stream of a
// decoder plug-in that does not tell it.
[[nodiscard]] inline std::uint64_t frame_count_of(const SourceStart& source) noexcept {
    switch (source.kind) {
    case SourceKind::decoded:
        return source.decoded->frame_count();
    case SourceKind::ima:
        return source.ima->frame_count;
    case SourceKind::stream:
        return source.stream->format == StreamFormat::vorbis ? 0 : source.stream->frame_count;
    case SourceKind::vorbis:
        return source.vorbis->frame_count();
    case SourceKind::plugin:
        return source.plugin->info.frame_count;
    case SourceKind::mp3:
        return source.mp3->frame_count();
    }
    return 0;
}

// Whether the sound of `source` goes on after the end of its loop. A stream
// knows it from the kept frames of its ending, also when its file does not
// tell its length.
[[nodiscard]] inline bool has_ending(const SourceStart& source) noexcept {
    if (source.kind != SourceKind::stream) {
        // A sound that is shorter than its loop has no part after it.
        return source.loop_end > 0 && !source.pads;
    }
    const StreamEnding* const kept = source.stream->ending;
    return source.stream->ending_goes_on || (kept != nullptr && kept->frames > 0);
}

// The sample rate and the frames of a sound: 0 for a stream, which tells them
// when it opens.
struct SoundLength {
    std::uint32_t sample_rate = 0;
    std::uint64_t frame_count = 0;
};
[[nodiscard]] inline SoundLength length_of(const SoundData& sound) noexcept {
    if (sound.kind == SourceKind::stream) {
        return {};
    }
    SourceStart source;
    source.kind = sound.kind;
    source.decoded = sound.decoded;
    source.vorbis = sound.vorbis;
    source.plugin = sound.plugin;
    source.mp3 = sound.mp3;
    source.ima = &sound.ima;
    return {.sample_rate = sample_rate_of(source), .frame_count = frame_count_of(source)};
}

// The length of a sound for the game (rkau_instance_get_length).
struct FileLength {
    enum class Kind : std::uint8_t { unknown, exact, estimate };
    double seconds = 0.0;
    Kind kind = Kind::unknown;

    // The length of `frames` frames.
    [[nodiscard]] static FileLength make(Kind kind, double frames,
                                         std::uint32_t sample_rate) noexcept {
        return {.seconds = frames / static_cast<double>(sample_rate), .kind = kind};
    }
};

// The shortest loop of a sound that is not a stream, in frames.
[[nodiscard]] inline std::uint64_t min_loop_frames_of(SourceKind kind,
                                                      std::uint32_t sample_rate) noexcept {
    return kind == SourceKind::decoded ? 1 : min_loop_frames(min_memory_loop_seconds, sample_rate);
}

// One frame of a voice, in front left and front right.
struct Frame {
    float left = 0.0F;
    float right = 0.0F;
};

// Work memory for the frames that one voice reads for a part of a block:
// the frame before the play position, then the frames from it on. One
// buffer is enough for all voices, because they mix in turns.
struct SourceBuffer {
    // The most frames that a voice moves on with one read.
    static constexpr std::uint32_t max_advance = 1024;
    // The resampler reads the frame before the play position, the one at it,
    // and the two after it.
    static constexpr std::uint32_t frames_ahead = 3;

    std::array<float, 1 + max_advance + frames_ahead> left{};
    std::array<float, 1 + max_advance + frames_ahead> right{};
    // The frames of the ending during a crossfade.
    std::array<float, max_advance + frames_ahead> ending_left{};
    std::array<float, max_advance + frames_ahead> ending_right{};
};

// What VoiceSource::read() put into the buffer.
struct SourceRead {
    // The frames from the play position on that the source has.
    std::uint32_t frames = 0;
    // The sound ends after them. When it does not, and there are fewer
    // frames than the read asked for, a stream block is late, or, with
    // `damaged`, the file has no good frame there.
    bool ended = false;
    bool damaged = false;
};

// The frames of one voice that decodes while it plays (a file in memory or
// a stream), on the audio thread. It keeps the frames around the play
// position that the resampler reads. The frame before the first one and the
// frames after the last one are silence; a loop reads on from its start.
class VoiceSource {
  public:
    // Starts at the frame `frame` of `start`, which is not decoded. For a
    // stream, that is always its first frame, where the ring starts. The frame
    // before the first one of a pass is the last one of the pass before for
    // `later_pass`, else silence. A start of a sound in memory in the middle
    // decodes up to that frame.
    void start(const SourceStart& start, bool loop, std::uint64_t frame, bool later_pass) noexcept;

    // Puts the frame before the play position and the frames from it on into
    // `buffer`: as many as the resampler needs while the voice moves on by
    // `advance` frames, at most SourceBuffer::max_advance, and at the place
    // where it is then. Silence follows the last frame of the sound.
    [[nodiscard]] SourceRead read(SourceBuffer& buffer, std::uint32_t advance) noexcept;
    // Moves the play position `frames` frames forward, after a read() into
    // `buffer` that gave at least these frames.
    void advance(const SourceBuffer& buffer, std::uint32_t frames) noexcept;

    // Lets the source leave its loop, whose pass ends at `loop_end`: it goes on
    // to the end of its sound. `frame` is the play position, which is `behind`
    // frames after the last advance(). The frames of the next pass that the
    // source read already do not play, unless the play position is there.
    void leave_loop(std::uint64_t frame, std::uint64_t loop_end, std::uint32_t behind) noexcept;
    // Lets the source leave its loop at once: from the play position
    // on, the loop crosses over in `cross_frames` frames to the ending, the
    // frames from `ending` on.
    void cross_to_ending(std::uint64_t ending, std::uint32_t cross_frames) noexcept;

    // The channels of the sound: 1 or 2, or 0 before the start.
    [[nodiscard]] std::uint32_t channel_count() const noexcept { return channel_count_; }

    // True when the source ended because a stream read failed, not at the
    // end of the sound.
    [[nodiscard]] bool failed() const noexcept { return failed_; }

    // The frames of the sound of a stream that ended a pass at the end of the
    // sound: 0 until then.
    [[nodiscard]] std::uint64_t sound_length() const noexcept { return sound_length_; }

    // The next frame of the sound that the source reads: at the end of the
    // sound, its length.
    [[nodiscard]] std::uint64_t next_frame() const noexcept { return frame_; }

  private:
    // Damaged: the bytes are there, and the search for a good MP3 frame goes on
    // in the next read.
    enum class Read : std::uint8_t { frame, end, late, damaged };

    // Reads up to `count` frames that follow each other into `left` and
    // `right`, and gives their count in `count`.
    [[nodiscard]] Read read_run(float* left, float* right, std::uint32_t& count) noexcept;
    // read_run() for a loop whose sound can end before the loop end.
    [[nodiscard]] Read read_padded(float* left, float* right, std::uint32_t& count) noexcept;
    // Reads the next `count` frames of the crossfade, or its last ones, into
    // `buffer` from the index `first` on. Gives their count in `count`.
    [[nodiscard]] Read read_crossfade(SourceBuffer& buffer, std::uint32_t first,
                                      std::uint32_t& count) noexcept;
    // Reads `count` frames, with silence for the ones that the source does not
    // have. Gives the count of the ones that it has.
    std::uint32_t read_all(float* left, float* right, std::uint32_t count) noexcept;
    // Reads `count` frames of the ending from the one of the crossfade on,
    // and leaves the source after them. Gives the count of the ones that the
    // ending has.
    std::uint32_t read_ending(float* left, float* right, std::uint32_t count) noexcept;
    // Goes on with the loop at `frame`, after read_ending().
    void return_to_loop(std::uint64_t frame) noexcept;
    // Lets a stream go to the frame `index` of its ending. It does not use the
    // blocks of its loop any more.
    void enter_ending(std::uint32_t index) noexcept;
    // read_run() for the ending of a stream.
    [[nodiscard]] Read read_stream_ending(float* left, float* right, std::uint32_t& count) noexcept;
    void copy_ending(std::uint32_t index, std::uint32_t count, float* left,
                     float* right) const noexcept;
    // The share of the ending in the frame `index` of the crossfade.
    [[nodiscard]] float ending_share(std::uint32_t index) const noexcept {
        return std::min(static_cast<float>(index + 1) / static_cast<float>(cross_frames_ + 1),
                        1.0F);
    }
    // Drops the frames to skip of a source that gives single frames.
    [[nodiscard]] Read drop_frames() noexcept;
    // read_run() with no loop end before the end of the sound.
    [[nodiscard]] Read read_on(float* left, float* right, std::uint32_t& count) noexcept;
    // The most frames that the pass still has before its loop end.
    [[nodiscard]] std::uint32_t frames_left(std::uint32_t count) const noexcept;
    // Moves a source that is not a stream to `frame` of the sound.
    void seek(std::uint64_t frame) noexcept;
    // Goes back to the loop start at the loop end.
    [[nodiscard]] Read jump() noexcept;
    [[nodiscard]] Read read_frame(Frame& out) noexcept;
    // Decodes the next Vorbis packet with frames, when the last one has none
    // left.
    [[nodiscard]] Read next_packet() noexcept;
    [[nodiscard]] Read next_file_packet() noexcept;
    // Decodes the next MP3 frame, when the last one has no frames left.
    [[nodiscard]] Read next_mp3_packet() noexcept;
    // At the end of a file in memory: goes back to the loop start. Gives
    // Read::end when the source does not loop.
    [[nodiscard]] Read end_file() noexcept;
    // Gives the next frames of `interleaved_`.
    void read_interleaved(float* left, float* right, std::uint32_t& count) noexcept;
    // Copies decoded samples.
    [[nodiscard]] Read read_decoded(float* left, float* right, std::uint32_t& count) noexcept;
    [[nodiscard]] Read next_stream_packet() noexcept;
    // The same for an MP3 stream.
    [[nodiscard]] Read next_mp3_stream_packet() noexcept;
    // One step over its bytes. Adds the bytes with no sound to `silent_bytes`.
    [[nodiscard]] Read step_mp3_stream(std::size_t& silent_bytes) noexcept;
    [[nodiscard]] Read read_ima(Frame& out) noexcept;
    // Moves the reader of IMA ADPCM to `frame`.
    void seek_ima(std::uint64_t frame) noexcept;
    [[nodiscard]] Read read_stream_wav(Frame& out) noexcept;
    [[nodiscard]] Read read_stream_ima(Frame& out) noexcept;
    // Decodes the next frames of a decoder plug-in, when the last ones are
    // used.
    [[nodiscard]] Read next_plugin_frames() noexcept;
    // The formats whose packets have interleaved samples: the decoder plug-ins
    // and MP3. next_interleaved() gets the next packet when the last one is used.
    [[nodiscard]] bool has_interleaved_packets() const noexcept;
    [[nodiscard]] Read next_interleaved() noexcept;
    [[nodiscard]] Read decode_plugin_file() noexcept;
    [[nodiscard]] Read decode_plugin_stream() noexcept;
    // Makes the voice of a decoder plug-in ready for the frame `frame` of a
    // pass.
    void seek_plugin(std::uint64_t frame) noexcept;
    // The next frame of the IMA ADPCM block that the reader is in.
    void ima_frame(Frame& out) noexcept;
    // Takes `count` frames of a packet, after the frames to skip.
    void set_packet(std::uint32_t count) noexcept;

    // The bytes at the cursor. Also marks a failed read (failed()).
    [[nodiscard]] RingCursor::Bytes stream_bytes(RingCursor::View& out) noexcept;
    // At the end of a pass: goes to the next pass when the source loops.
    // Gives Read::end when it does not, and Read::frame when it does.
    [[nodiscard]] Read next_pass() noexcept;
    // The same at the end of the bytes of a pass. A pass with silence at its
    // end gives Read::end: read_run() goes on.
    [[nodiscard]] Read end_bytes() noexcept { return pads_ ? Read::end : next_pass(); }
    // Makes the decoder of a stream ready for the frame `frame`, which comes
    // after `skip` frames of the bytes at the cursor. `state` is the state of
    // a Vorbis or MP3 decoder there, empty for the start of the audio.
    void start_part(std::uint64_t frame, std::uint64_t skip,
                    std::span<const std::byte> state) noexcept;
    // Moves the cursor to the end of the pass (for WAV bytes after the
    // samples). Gives Read::frame when it is there.
    [[nodiscard]] Read skip_to_pass_end() noexcept;

    SourceKind kind_ = SourceKind::decoded;
    bool loop_ = false;
    // The next frame of the sound that the source reads, where a loop goes
    // back to, and the end of the loop. The end is 0 when the source finds it
    // at the end of its bytes. For IMA ADPCM files and WAV streams it is always
    // known, also with no loop.
    std::uint64_t frame_ = 0;
    std::uint64_t loop_start_ = 0;
    std::uint64_t loop_end_ = 0;
    std::uint32_t channel_count_ = 0;
    // The sound can end before the loop end, and it did in this pass: the
    // source gives silence up to the loop end.
    bool pads_ = false;
    bool in_silence_ = false;
    // For pads_: the frames of the sound, or 0 when they are not known.
    std::uint64_t frame_count_ = 0;

    // The frame before the play position, the one at it and the two after
    // it. The source read `ahead_` frames from the one at the play position
    // on.
    std::array<Frame, 1 + SourceBuffer::frames_ahead> window_{};
    std::uint32_t ahead_ = 0;
    // The source must first read the frame before the play position, because
    // the voice starts in the middle of the sound.
    bool reads_before_ = false;
    // The source gave its last frame.
    bool exhausted_ = false;
    // A stream read failed.
    bool failed_ = false;
    // The frames of this pass that the source read. A loop with no frames in a
    // pass ends, so that a broken file cannot loop with no end.
    std::uint64_t pass_frames_ = 0;
    // The frame at which the first pass ended in a loop, or 0.
    std::uint64_t sound_length_ = 0;

    // A stream leaves its loop at the end of the pass.
    bool leaves_loop_ = false;
    // The same, for the pass after the one that ends now.
    bool leaves_next_pass_ = false;
    // A stream plays the start of its ending from memory: its next frame.
    bool plays_ending_ = false;
    std::uint32_t ending_index_ = 0;

    // The crossfade from the loop to the ending: its length (0 for none), its
    // next frame, and the first frame of the ending.
    std::uint32_t cross_frames_ = 0;
    std::uint32_t cross_index_ = 0;
    std::uint64_t ending_ = 0;

    // The frames that the source still drops after a seek.
    std::uint64_t skip_ = 0;

    // The last packet, and the next frame of it: the channels of a Vorbis
    // packet, or the interleaved samples of an MP3 file or a decoder plug-in.
    const float* const* packet_ = nullptr;
    const float* interleaved_ = nullptr;
    std::uint32_t packet_frames_ = 0;
    std::uint32_t packet_index_ = 0;

    // decoded
    const codec::DecodedSound* decoded_ = nullptr;

    // vorbis
    codec::VorbisReader reader_;

    // mp3
    codec::Mp3Reader mp3_reader_;

    // ima
    const ImaSound* ima_sound_ = nullptr;
    // IMA ADPCM: the reader of the block that plays, the frames of the block
    // that it did not give yet, and the bytes of the block.
    codec::ImaBlockReader ima_;
    std::uint32_t ima_frames_left_ = 0;
    std::uint32_t ima_block_size_ = 0;

    // plugin, also for a stream: the decoder, the voice memory, and the
    // frames that the plug-in gave, in packet_frames_ and packet_index_.
    const DecoderType* plugin_type_ = nullptr;
    const rkau_decoder_info* plugin_info_ = nullptr;
    void* plugin_voice_ = nullptr;
    float* plugin_frames_ = nullptr;
    // The encoded audio of a file in memory, and the next byte.
    std::string_view plugin_data_;
    std::size_t plugin_cursor_ = 0;

    // stream
    codec::VorbisDecoder decoder_;
    codec::Mp3StreamDecoder mp3_decoder_;
    StreamSlot* stream_ = nullptr;
    RingCursor cursor_;
};

} // namespace rakit::audio
