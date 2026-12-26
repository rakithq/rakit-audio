// The first steps of an MP3 stream: where the audio of its file starts and ends
// (docs/adr/0030-mp3-streams.md).
#pragma once

#include "codec/mp3_stream.hpp"
#include "core/prepare.hpp"
#include "core/stream_window.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

namespace rakit::audio {

// Finds the audio of an MP3 file from the bytes in the ring of its stream, on
// the game thread. It reads no tag as a whole: the ring starts again after it.
class Mp3Opening {
  public:
    // The ring gets the file from its first byte on. `is_mp3` tells that the
    // file starts as an MP3 file. Else other bytes come first, or it is no MP3
    // file.
    void start(bool is_mp3) noexcept;
    [[nodiscard]] bool has_started() const noexcept { return step_ != Step::none; }
    [[nodiscard]] bool is_mp3() const noexcept { return is_mp3_; }

    // Goes on with `ring`, the bytes that the ring has from ring_offset() on.
    // Gives Prepare::wait when it needs more bytes: then call it again at the
    // next update, after the ring started again at ring_offset() when
    // needs_new_ring() is true. Gives Prepare::failed when the file has no audio
    // or a read failed.
    [[nodiscard]] std::expected<void, Prepare> run(const StreamFile& file,
                                                   std::string_view ring) noexcept;
    [[nodiscard]] bool needs_new_ring() const noexcept { return needs_new_ring_; }
    // The ring starts again at ring_offset().
    void set_new_ring() noexcept { needs_new_ring_ = false; }
    [[nodiscard]] std::uint64_t ring_offset() const noexcept { return ring_offset_; }

    // The audio starts at audio(). A run() that fails before this found none.
    [[nodiscard]] bool has_audio() const noexcept { return step_ == Step::end_tags; }
    // After run(): the audio with its places in the file, the byte after it, and
    // whether audio() knows all frames of the file.
    [[nodiscard]] const codec::Mp3Start& audio() const noexcept { return audio_; }
    [[nodiscard]] std::uint64_t audio_end() const noexcept { return audio_end_; }
    [[nodiscard]] bool knows_all() const noexcept { return knows_all_; }

  private:
    enum class Step : std::uint8_t {
        none,
        // The tags at the start.
        tags,
        // The first frame, right after the tags.
        first_frame,
        // The first frame at any place, as the size of a tag is wrong or other
        // bytes come first.
        scan,
        // The tags at the end.
        end_tags,
    };
    // The bytes of the ring without the tags at the end of the file.
    struct Bytes {
        std::string_view bytes;
        // The byte of the file after them.
        std::uint64_t end = 0;
        // The ring has the end of the file.
        bool has_end = false;
    };

    [[nodiscard]] Bytes without_end_tags(std::string_view ring,
                                         std::uint64_t file_size) const noexcept;
    [[nodiscard]] std::expected<void, Prepare> pass_tags(const Bytes& ring,
                                                         std::uint64_t file_size) noexcept;
    [[nodiscard]] std::expected<void, Prepare> find_audio(const Bytes& ring) noexcept;
    [[nodiscard]] std::expected<void, Prepare> find_end(const StreamFile& file) noexcept;
    // Asks for a ring that starts at the byte `offset` of the file.
    [[nodiscard]] std::unexpected<Prepare> want_ring(std::uint64_t offset) noexcept;

    Step step_ = Step::none;
    bool is_mp3_ = false;
    bool needs_new_ring_ = false;
    std::uint64_t ring_offset_ = 0;
    // The byte of the file that the step looks at.
    std::uint64_t offset_ = 0;
    codec::Mp3Start audio_;
    std::uint64_t audio_end_ = 0;
    bool knows_all_ = false;
    StreamWindow end_window_;
    std::uint32_t end_tags_seen_ = 0;
};

} // namespace rakit::audio
