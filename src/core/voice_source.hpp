// The voice source: where a voice gets its frames from. The mixer pulls
// frames in order and does not know the load mode: decoded samples, a Vorbis
// file in memory (compressed) or a stream ring.
#pragma once

#include "codec/vorbis.hpp"
#include "codec/wav.hpp"
#include "core/stream_ring.hpp"

#include <cstddef>
#include <cstdint>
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
    bool loop = false;
};

// One frame of a voice, in front left and front right.
struct Frame {
    float left = 0.0F;
    float right = 0.0F;
};

enum class SourceState : std::uint8_t {
    // now() and next() are valid.
    ready,
    // The sound ended: there is no frame at the play position.
    ended,
    // A stream block is late. The voice waits at its position and plays
    // silence; a later resume() goes on.
    starved,
};

// The frames of one voice, on the audio thread. It keeps the frame at the
// play position and the frame after it, for the resampler.
class VoiceSource {
  public:
    // Starts at the first frame of `start`. It decodes nothing yet.
    void start(const SourceStart& start) noexcept;

    // Reads the frames that a start or an advance needs.
    [[nodiscard]] SourceState resume() noexcept;
    // Moves the play position `frames` frames forward. A looped source goes
    // back to its first frame after its last one.
    [[nodiscard]] SourceState advance(std::uint32_t frames) noexcept {
        pending_ += frames;
        return resume();
    }

    // Decoded samples need no decode step: the mixer reads them directly,
    // which is much faster for each frame. resume(), advance(), now() and
    // next() are only for the other kinds.
    [[nodiscard]] bool is_decoded() const noexcept { return kind_ == SourceKind::decoded; }
    [[nodiscard]] const codec::DecodedSound& decoded() const noexcept { return *decoded_; }
    [[nodiscard]] bool loops() const noexcept { return loop_; }
    // The frame of the decoded samples at the play position.
    [[nodiscard]] std::size_t decoded_position() const noexcept { return read_index_; }
    void set_decoded_position(std::size_t position) noexcept { read_index_ = position; }

    // The frame at the play position.
    [[nodiscard]] Frame now() const noexcept { return now_; }
    // The frame after it, or silence after the last frame.
    [[nodiscard]] Frame next() const noexcept { return next_; }
    [[nodiscard]] std::uint32_t sample_rate() const noexcept { return sample_rate_; }

  private:
    enum class Read : std::uint8_t { frame, end, starved };
    enum class Bytes : std::uint8_t { ok, starved, failed };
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
    [[nodiscard]] Read read_stream_wav(Frame& out) noexcept;
    [[nodiscard]] Read read_stream_vorbis(Frame& out) noexcept;
    // A frame from the last Vorbis packet.
    void window_frame(Frame& out) noexcept;
    void set_window(const codec::VorbisPacket& packet) noexcept;

    [[nodiscard]] Bytes stream_bytes(ByteView& out) noexcept;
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
    std::uint32_t sample_rate_ = 0;

    // The frame at the play position and the one after it.
    Frame now_;
    Frame next_;
    bool primed_ = false;
    bool next_valid_ = false;
    bool next_needed_ = false;
    // Frames that an advance did not move yet, because a block was late.
    std::uint32_t pending_ = 0;
    // The frames of this pass through the file. A loop with no frames in a
    // pass ends, so that a broken file cannot loop with no end.
    std::uint64_t pass_frames_ = 0;

    // decoded: the samples, and the frame at the play position
    const codec::DecodedSound* decoded_ = nullptr;
    std::size_t read_index_ = 0;

    // vorbis and stream vorbis
    codec::VorbisDecoder decoder_;
    std::string_view file_;
    std::size_t file_offset_ = 0;
    const float* const* window_ = nullptr;
    std::uint32_t window_count_ = 0;
    std::uint32_t window_index_ = 0;

    // stream
    StreamSlot* stream_ = nullptr;
    std::uint32_t block_ = 0;
    std::uint32_t offset_ = 0;
    bool mirror_valid_ = false;
};

} // namespace rakit::audio
