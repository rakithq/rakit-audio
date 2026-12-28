// The search for the frames of an MP3 stream, before its voice starts
// (docs/adr/0030-mp3-streams.md).
#pragma once

#include "codec/mp3_frames.hpp"
#include "codec/mp3_stream.hpp"
#include "core/prepare.hpp"
#include "core/ring_cursor.hpp"
#include "core/stream_places.hpp"
#include "core/stream_ring.hpp"
#include "core/stream_window.hpp"
#include "core/voice_source.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace rakit::audio {

// What one stream knows about the frames of its file, on the game thread.
class Mp3Search {
  public:
    // The audio of the file: `start` with its places in the file, and the byte
    // after the last frame. `places` has the counted frames of the sound, or is
    // null. `whole` tells that `start` knows all frames of the file.
    void start(const codec::Mp3Start& start, std::uint64_t data_end, StreamPlaces* places,
               bool whole) noexcept;

    [[nodiscard]] const codec::Mp3Start& audio() const noexcept { return start_; }
    [[nodiscard]] std::uint64_t data_end() const noexcept { return data_end_; }
    [[nodiscard]] StreamPlaces* places() const noexcept { return places_; }

    // The frames of the sound, or 0 when only a count tells them.
    [[nodiscard]] std::uint64_t length() const noexcept;
    // The length for the game: with no count, an estimate from the size of the
    // audio and the bit rate of its first frames.
    [[nodiscard]] FileLength file_length() const noexcept;
    // The frames of silence before the sound, in the first MP3 frames.
    [[nodiscard]] std::uint64_t silence_before() const noexcept { return silence().before; }
    // The encoder added silence at the end, and only a count tells where.
    [[nodiscard]] bool has_unknown_end() const noexcept {
        return start_.encoder.has_silence && total() == 0;
    }

    // Each MP3 frame of the file has the same bit rate, as far as start() can see,
    // so its number tells its place, and the other way round.
    [[nodiscard]] bool has_one_bit_rate() const noexcept { return one_bit_rate_; }
    // Prepares the search for a play that loops, whose places must be exact. Then
    // the bit rate tells the places only when all MP3 frames surely have the same
    // one, and places() has none: in a damaged file they differ, and a loop needs
    // its start and its end from the same source.
    void start_loop() noexcept;

    // The MP3 frame that has the frame `frame` of the sound.
    [[nodiscard]] std::uint64_t packet_of(std::uint64_t frame) const noexcept {
        return (frame + silence_before()) / start_.header.frame_count;
    }
    // True when places() has the MP3 frames up to `packet`, or all of them.
    [[nodiscard]] bool knows(std::uint64_t packet) const noexcept {
        return places_ != nullptr && (places_->complete() || packet < places_->packets());
    }

    // The place for a decode from the frame `frame` of the sound. The decoder
    // `decoder` then has its state there. Gives Prepare::wait while the host
    // reads: call it again with the same values, and no other function, until
    // it gives a result. Prepare::failed: has_one_bit_rate() can be false now;
    // else the frame is not in the file.
    [[nodiscard]] std::expected<StreamPlace, Prepare>
    find(const StreamFile& file, std::uint64_t frame,
         const codec::Mp3StreamDecoder& decoder) noexcept;
    // The same for the start of a play. With no exact place, it gives one near
    // the frame, from the table of the encoder or from the mean bit rate:
    // start_is_exact() is false then. Gives Prepare::ended when the file ends
    // before the frame.
    [[nodiscard]] std::expected<StreamPlace, Prepare>
    find_start(const StreamFile& file, std::uint64_t frame,
               const codec::Mp3StreamDecoder& decoder) noexcept;
    [[nodiscard]] bool start_is_exact() const noexcept { return exact_; }

    // The ring has other bytes now: the search reads the ones that it needs
    // again.
    void forget_ring() noexcept { window_.start(0); }

  private:
    enum class Step : std::uint8_t { begin, sync, walk };

    // The MP3 frames of the file that give sound, or 0 when they are not known.
    [[nodiscard]] std::uint64_t total() const noexcept;
    [[nodiscard]] codec::Mp3Silence silence() const noexcept;
    // The bytes of each MP3 frame for one bit rate.
    [[nodiscard]] double exact_size() const noexcept;
    // The bytes of the audio.
    [[nodiscard]] std::uint64_t audio_size() const noexcept { return data_end_ - start_.audio; }
    // Puts the walk of find() at its first frame. Gives false when nothing tells
    // the place of the MP3 frame.
    [[nodiscard]] bool begin(std::uint64_t packet) noexcept;
    // The same for a place near it, or for the start of the audio when that is
    // near. Gives false for an MP3 frame after the end.
    [[nodiscard]] bool begin_near(std::uint64_t packet) noexcept;
    void begin_at(std::uint64_t offset, std::uint64_t counted_from, std::uint64_t packet) noexcept;
    // The walk of find() and find_start() up to its result.
    [[nodiscard]] std::expected<StreamPlace, Prepare>
    walk(const StreamFile& file, std::uint64_t frame,
         const codec::Mp3StreamDecoder& decoder) noexcept;
    [[nodiscard]] std::unexpected<Prepare> not_one_bit_rate() noexcept;
    // Moves offset_ from a calculated place to the frame there.
    [[nodiscard]] std::expected<void, Prepare> sync_calculated(const StreamFile& file) noexcept;
    [[nodiscard]] std::expected<StreamPlace, Prepare>
    walk_to(const StreamFile& file, std::uint64_t packet,
            const codec::Mp3StreamDecoder& decoder) noexcept;
    [[nodiscard]] std::expected<StreamPlace, Prepare>
    walk_near(const StreamFile& file, const codec::Mp3StreamDecoder& decoder) noexcept;
    // Moves offset_ to the first frame from there on.
    [[nodiscard]] std::expected<void, Prepare> sync(const StreamFile& file) noexcept;
    // The MP3 frames before one that a decoder must have for it, when each of
    // them has `size` bytes.
    [[nodiscard]] std::uint64_t frames_before(double size) const noexcept;
    // The byte near the MP3 frame `packet`.
    [[nodiscard]] std::uint64_t near_offset(std::uint64_t packet) const noexcept;
    // The bytes at offset_, and whether the audio ends at their end.
    struct Bytes {
        std::string_view bytes;
        bool last = false;
    };
    [[nodiscard]] std::expected<Bytes, Prepare> read(const StreamFile& file,
                                                     std::size_t size) noexcept;
    // One step of walk_to() over the frame at offset_, or over junk.
    [[nodiscard]] std::expected<void, Prepare>
    move_on(const Bytes& bytes, std::uint64_t packet,
            const codec::Mp3StreamDecoder& decoder) noexcept;
    [[nodiscard]] std::size_t warm_up() const noexcept {
        return codec::mp3_warm_up_frames(start_.header.frame_count);
    }

    codec::Mp3Start start_;
    std::uint64_t data_end_ = 0;
    StreamPlaces* places_ = nullptr;
    // The MP3 frames that give sound, or 0 when nothing but a count tells them.
    std::uint64_t packets_ = 0;
    bool one_bit_rate_ = false;

    StreamWindow window_;
    Step step_ = Step::begin;
    // The next MP3 frame: its byte, and its number from counted_from_ on.
    std::uint64_t offset_ = 0;
    std::uint64_t packet_ = 0;
    std::uint64_t counted_from_ = 0;
    // The walk goes over the calculated places of one bit rate.
    bool calculated_ = false;
    // walk_near(): the bytes that the decoder has of the frames before.
    std::uint64_t main_bytes_ = 0;
    // The walk goes to the MP3 frame, and not to one near it.
    bool exact_ = true;
};

// Counts the MP3 frames of a stream from its ring, and puts their places into
// the table of the sound.
class Mp3Count {
  public:
    enum class Result : std::uint8_t {
        // The table has the frame, or all frames of the file.
        done,
        // The host did not read the next block yet: call run() again.
        wait,
        // The host could not read a block.
        failed,
    };

    // Goes on after the last place of the table of `search`. `memory` is for
    // codec::Mp3PacketCounter. The ring must start again at first_byte() and end
    // at the end of the audio.
    void start(StreamSlot& slot, const Mp3Search& search, std::span<std::byte> memory) noexcept;
    [[nodiscard]] std::uint64_t first_byte() const noexcept { return first_byte_; }
    // Counts up to the MP3 frame `packet`.
    [[nodiscard]] Result run(std::uint64_t packet) noexcept;

  private:
    codec::Mp3PacketCounter counter_;
    RingCursor cursor_;
    StreamPlaces* places_ = nullptr;
    std::uint64_t data_end_ = 0;
    std::uint64_t first_byte_ = 0;
    // The next MP3 frame, counted from the byte counted_from_ on.
    std::uint64_t packet_ = 0;
    std::uint64_t counted_from_ = 0;
};

} // namespace rakit::audio
