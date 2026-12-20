// The voice source: where a voice gets its frames from. The mixer reads
// decoded samples directly; a voice that decodes while it plays pulls its
// frames in order from a voice source: a Vorbis or IMA ADPCM file in memory
// (compressed) or a stream ring.
#pragma once

#include "codec/ima_adpcm.hpp"
#include "codec/vorbis.hpp"
#include "codec/vorbis_file.hpp"
#include "codec/wav.hpp"
#include "core/markers.hpp"
#include "core/plugins.hpp"
#include "core/stream_ring.hpp"
#include "rakit_audio.h"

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
};

// True for a kind whose real voices need a decoder slot.
[[nodiscard]] constexpr bool needs_decoder(SourceKind kind) noexcept {
    return kind == SourceKind::vorbis || kind == SourceKind::plugin;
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

// What a loaded sound gives to a play: its kind and where its data is. The
// event store keeps one for each sound, at an address that does not change.
struct SoundData {
    SourceKind kind = SourceKind::decoded;
    // For decoded.
    const codec::DecodedSound* decoded = nullptr;
    // For vorbis.
    const codec::VorbisFile* vorbis = nullptr;
    // For stream: the path for the host stream interface.
    std::string_view path;
    // For ima.
    ImaSound ima;
    // For plugin.
    const PluginSound* plugin = nullptr;
    // The marker points of the sound.
    std::span<const MarkerPoint> markers;
};

// What the game thread gives to the audio thread to start a voice.
struct SourceStart {
    SourceKind kind = SourceKind::decoded;
    const codec::DecodedSound* decoded = nullptr;
    // For vorbis: the file, and the memory of its reader. For plugin: the
    // memory of the voice, empty for a virtual voice.
    const codec::VorbisFile* vorbis = nullptr;
    std::span<std::byte> reader_memory;
    // For plugin: the sound, which does not move while it plays.
    const PluginSound* plugin = nullptr;
    // For stream: the stream, ready to play.
    StreamSlot* stream = nullptr;
    // For ima: the sound, which does not move while it plays.
    const ImaSound* ima = nullptr;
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
    }
    return 0;
}

// The frames of one pass of the sound of `source`: 0 for a Vorbis stream,
// whose length only its end tells, and for a stream of a decoder plug-in
// that does not tell it.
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
    }
    return 0;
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
};

// What VoiceSource::read() put into the buffer.
struct SourceRead {
    // The frames from the play position on that the source has.
    std::uint32_t frames = 0;
    // The sound ends after them. When it does not, and there are fewer
    // frames than the read asked for, a stream block is late.
    bool ended = false;
};

// The frames of one voice that decodes while it plays (a file in memory or
// a stream), on the audio thread. It keeps the frames around the play
// position that the resampler reads. The frame before the first one and the
// frames after the last one are silence; a loop reads on from the first
// frame.
class VoiceSource {
  public:
    // Starts at the first frame of `start`, which is not decoded. It
    // decodes nothing yet.
    void start(const SourceStart& start, bool loop) noexcept;

    // Moves a source that is not a stream, right after its start, to the
    // frame `frame` of a pass. The frame before the first one is the last
    // one of the pass before for `later_pass`, else silence.
    void seek(std::uint64_t frame, bool later_pass) noexcept;

    // Puts the frame before the play position and the frames from it on into
    // `buffer`: as many as the resampler needs while the voice moves on by
    // `advance` frames, at most SourceBuffer::max_advance, and at the place
    // where it is then. Silence follows the last frame of the sound.
    [[nodiscard]] SourceRead read(SourceBuffer& buffer, std::uint32_t advance) noexcept;
    // Moves the play position `frames` frames forward, after a read() into
    // `buffer` that gave at least these frames.
    void advance(const SourceBuffer& buffer, std::uint32_t frames) noexcept;

    // The channels of the sound: 1 or 2, or 0 before the start.
    [[nodiscard]] std::uint32_t channel_count() const noexcept { return channel_count_; }

    // True when the source ended because a stream read failed, not at the
    // end of the sound.
    [[nodiscard]] bool failed() const noexcept { return failed_; }

    // The frames of one pass of a Vorbis stream, known after its first
    // loop: 0 until then.
    [[nodiscard]] std::uint64_t pass_length() const noexcept { return pass_length_; }

  private:
    enum class Read : std::uint8_t { frame, end, late };
    enum class Bytes : std::uint8_t { ok, late, failed };
    // Bytes of a stream from the cursor that are next to each other in
    // memory: the rest of the block, and the next block when it is done and
    // in the same pass.
    struct ByteView {
        const char* data = nullptr;
        std::size_t size = 0;
        bool includes_next = false;
    };

    // Reads up to `count` frames that follow each other into `left` and
    // `right`, and gives their count in `count`.
    [[nodiscard]] Read read_run(float* left, float* right, std::uint32_t& count) noexcept;
    [[nodiscard]] Read read_frame(Frame& out) noexcept;
    // Decodes the next Vorbis packet with frames, when the last one has none
    // left.
    [[nodiscard]] Read next_packet() noexcept;
    [[nodiscard]] Read next_file_packet() noexcept;
    [[nodiscard]] Read next_stream_packet() noexcept;
    [[nodiscard]] Read read_ima(Frame& out) noexcept;
    // Moves the reader of IMA ADPCM to `frame`.
    void seek_ima(std::uint64_t frame) noexcept;
    [[nodiscard]] Read read_stream_wav(Frame& out) noexcept;
    [[nodiscard]] Read read_stream_ima(Frame& out) noexcept;
    // Decodes the next frames of a decoder plug-in, when the last ones are
    // used.
    [[nodiscard]] Read next_plugin_frames() noexcept;
    [[nodiscard]] Read decode_plugin_file() noexcept;
    [[nodiscard]] Read decode_plugin_stream() noexcept;
    // Takes `count` frames of the decoder plug-in, after the frames to skip.
    void set_plugin_frames(std::uint32_t count) noexcept;
    // Makes the voice of a decoder plug-in ready for the frame `frame` of a
    // pass.
    void seek_plugin(std::uint64_t frame) noexcept;
    // The next frame of the IMA ADPCM block that the reader is in.
    void ima_frame(Frame& out) noexcept;
    void set_packet(const codec::VorbisPacket& packet) noexcept;

    // stream_bytes() is view_stream_bytes() that also marks a failed read
    // (failed()).
    [[nodiscard]] Bytes stream_bytes(ByteView& out) noexcept;
    [[nodiscard]] Bytes view_stream_bytes(ByteView& out) noexcept;
    void consume(std::size_t count) noexcept;
    [[nodiscard]] bool at_pass_end() const noexcept;
    [[nodiscard]] std::uint32_t block_bytes() const noexcept;
    // At the end of a pass: goes to the next pass when the source loops.
    // Gives Read::end when it does not, and Read::frame when it does.
    [[nodiscard]] Read next_pass() noexcept;
    // Moves the cursor to the end of the pass (for WAV bytes after the
    // samples). Gives Read::frame when it is there.
    [[nodiscard]] Read skip_to_pass_end() noexcept;

    SourceKind kind_ = SourceKind::decoded;
    bool loop_ = false;
    std::uint32_t channel_count_ = 0;

    // The frame before the play position, the one at it and the two after
    // it. The source read `ahead_` frames from the one at the play position
    // on.
    std::array<Frame, 1 + SourceBuffer::frames_ahead> window_{};
    std::uint32_t ahead_ = 0;
    // The source gave its last frame.
    bool exhausted_ = false;
    // A stream read failed.
    bool failed_ = false;
    // The frames of this pass that the source read. A loop with no frames in a
    // pass ends, so that a broken file cannot loop with no end.
    std::uint64_t pass_frames_ = 0;
    // The frames of the first pass that ended in a loop, or 0.
    std::uint64_t pass_length_ = 0;

    // The last Vorbis packet, and the next frame of it.
    const float* const* packet_ = nullptr;
    std::uint32_t packet_frames_ = 0;
    std::uint32_t packet_index_ = 0;

    // vorbis
    codec::VorbisReader reader_;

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
    // The frames that the next decodes drop after a seek.
    std::uint64_t plugin_skip_ = 0;
    // The encoded audio of a file in memory, and the next byte.
    std::string_view plugin_data_;
    std::size_t plugin_cursor_ = 0;

    // stream
    codec::VorbisDecoder decoder_;
    StreamSlot* stream_ = nullptr;
    std::uint32_t block_ = 0;
    std::uint32_t offset_ = 0;
    bool mirror_valid_ = false;
};

} // namespace rakit::audio
