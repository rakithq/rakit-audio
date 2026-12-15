// The voice source: where a voice gets its frames from. The mixer reads
// decoded samples directly; a voice that decodes while it plays pulls its
// frames in order from a voice source: a Vorbis file in memory (compressed)
// or a stream ring.
#pragma once

#include "codec/ima_adpcm.hpp"
#include "codec/vorbis.hpp"
#include "codec/wav.hpp"
#include "core/markers.hpp"
#include "core/stream_ring.hpp"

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
};

// True when a play of a sound of `kind` needs a slot of the decoder pool.
// IMA ADPCM needs no memory to decode.
[[nodiscard]] constexpr bool needs_decoder(SourceKind kind) noexcept {
    return kind == SourceKind::vorbis || kind == SourceKind::stream;
}

// The samples of an IMA ADPCM WAV file in memory.
struct ImaSound {
    codec::WavFormat format;
    // The bytes of the data chunk: whole blocks, and a part of a block at
    // the end.
    std::string_view samples;
    std::uint64_t frame_count = 0;
};

// What a loaded sound gives to a play: its kind and where its data is. The
// event store keeps one for each sound, at an address that does not change.
struct SoundData {
    SourceKind kind = SourceKind::decoded;
    // For decoded.
    const codec::DecodedSound* decoded = nullptr;
    // For vorbis: all bytes of the file.
    std::string_view file;
    // For stream: the path for the host stream interface.
    std::string_view path;
    // For ima.
    ImaSound ima;
    // The marker points of the sound.
    std::span<const MarkerPoint> markers;
};

// What the game thread gives to the audio thread to start a voice.
struct SourceStart {
    SourceKind kind = SourceKind::decoded;
    const codec::DecodedSound* decoded = nullptr;
    // For vorbis: an open decoder, and the bytes of the file.
    codec::VorbisDecoder decoder;
    std::string_view file;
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
        return source.decoder.sample_rate();
    case SourceKind::stream:
        return source.stream->sample_rate;
    case SourceKind::ima:
        return source.ima->format.sample_rate;
    }
    return 0;
}

// The frames of one pass of the sound of `source`, for the marker points
// at its end: 0 for a Vorbis source, which has no markers.
[[nodiscard]] inline std::uint64_t frame_count_of(const SourceStart& source) noexcept {
    switch (source.kind) {
    case SourceKind::decoded:
        return source.decoded->frame_count();
    case SourceKind::ima:
        return source.ima->frame_count;
    case SourceKind::stream:
        return source.stream->format == StreamFormat::wav ? source.stream->frame_count : 0;
    case SourceKind::vorbis:
        return 0;
    }
    return 0;
}

// One frame of a voice, in front left and front right.
struct Frame {
    float left = 0.0F;
    float right = 0.0F;
};

enum class SourceState : std::uint8_t {
    // window() is valid.
    ready,
    // The sound ended: there is no frame at the play position.
    ended,
    // A stream block is late. The voice waits at its position and plays
    // silence; a later resume() goes on.
    late,
};

// The four frames around the play position that the resampler reads: the
// one before it, the one at it, and the two after it.
using FrameWindow = std::array<Frame, 4>;

// The frames of one voice that decodes while it plays (a Vorbis file in
// memory or a stream), on the audio thread. It keeps the four frames that
// the resampler reads, in play order. The frame before the first one and
// the frames after the last one are silence; a loop reads on from the first
// frame.
class VoiceSource {
  public:
    // Starts at the first frame of `start`, which is not decoded. It
    // decodes nothing yet.
    void start(const SourceStart& start, bool loop) noexcept;

    // Reads the frames that a start or an advance needs.
    [[nodiscard]] SourceState resume() noexcept;
    // Moves the play position `frames` frames forward. A looped source goes
    // back to its first frame after its last one.
    [[nodiscard]] SourceState advance(std::uint32_t frames) noexcept {
        pending_ += frames;
        return resume();
    }

    // The frames around the play position.
    [[nodiscard]] const FrameWindow& window() const noexcept { return window_frames_; }

    // The channels of the sound: 1 or 2, or 0 before its first read.
    [[nodiscard]] std::uint32_t channel_count() const noexcept { return channel_count_; }

    // True when the source ended because a stream read failed, not at the
    // end of the sound.
    [[nodiscard]] bool failed() const noexcept { return failed_; }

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

    [[nodiscard]] Read read(Frame& out) noexcept;
    [[nodiscard]] Read read_vorbis(Frame& out) noexcept;
    [[nodiscard]] Read read_ima(Frame& out) noexcept;
    [[nodiscard]] Read read_stream_wav(Frame& out) noexcept;
    [[nodiscard]] Read read_stream_ima(Frame& out) noexcept;
    // The next frame of the IMA ADPCM block that the reader is in.
    void ima_frame(Frame& out) noexcept;
    [[nodiscard]] Read read_stream_vorbis(Frame& out) noexcept;
    // A frame from the last Vorbis packet.
    void window_frame(Frame& out) noexcept;
    void set_window(const codec::VorbisPacket& packet) noexcept;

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

    // The frames around the play position. `ahead_` frames from the one at
    // the play position on are read; the others are silence.
    FrameWindow window_frames_{};
    std::uint32_t ahead_ = 0;
    // The source gave its last frame.
    bool exhausted_ = false;
    // A stream read failed.
    bool failed_ = false;
    // Frames that an advance did not move yet, because a block was late.
    std::uint32_t pending_ = 0;
    // The frames of this pass through the file. A loop with no frames in a
    // pass ends, so that a broken file cannot loop with no end.
    std::uint64_t pass_frames_ = 0;

    // vorbis and stream vorbis
    codec::VorbisDecoder decoder_;
    std::string_view file_;
    std::size_t file_offset_ = 0;
    const float* const* window_ = nullptr;
    std::uint32_t window_count_ = 0;
    std::uint32_t window_index_ = 0;

    // ima
    const ImaSound* ima_sound_ = nullptr;
    // IMA ADPCM: the reader of the block that plays, the frames of the block
    // that it did not give yet, and the bytes of the block.
    codec::ImaBlockReader ima_;
    std::uint32_t ima_frames_left_ = 0;
    std::uint32_t ima_block_size_ = 0;

    // stream
    StreamSlot* stream_ = nullptr;
    std::uint32_t block_ = 0;
    std::uint32_t offset_ = 0;
    bool mirror_valid_ = false;
};

} // namespace rakit::audio
