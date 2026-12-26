// The search for a frame in an Ogg Vorbis stream
// (docs/adr/0024-start-position-and-loop-points.md). The file does not tell at
// which byte a frame is, but each of its pages tells the frame at its end.
#pragma once

#include "codec/vorbis.hpp"
#include "core/prepare.hpp"
#include "core/stream_window.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <string_view>

namespace rakit::audio {

// What a search found out about the length of an Ogg Vorbis file. The later plays
// of the file use it, so that they do not read its end again.
struct VorbisLength {
    // The file that it is for. The size is 0 for nothing.
    std::uint64_t file_size = 0;
    std::uint32_t serial = 0;
    // The position of the first frame.
    std::int64_t base = 0;
    std::uint64_t frame_count = 0;
    // See VorbisSearch.
    std::uint64_t data_end = 0;
    bool cut = false;
    bool gave_up = false;
};

// The search of one stream, on the game thread. Each function gives
// Prepare::wait while the host reads: call it again with the same values, and
// no other function, until it gives a result. Call length() first. The search
// uses the decoder of the stream, and leaves it at any place.
class VorbisSearch {
  public:
    static constexpr std::uint64_t no_limit = std::numeric_limits<std::uint64_t>::max();

    // `states` is memory for two decoder states, each of
    // codec::VorbisDecoder::state_size() bytes. The ring has `front`, the first
    // bytes of the file, whose size is `file_size`. `kept` is what an earlier
    // search found: the search uses it when it is for the same file.
    void start(const codec::VorbisDecoder& decoder, std::span<std::byte> states,
               std::string_view front, std::uint64_t file_size, const VorbisLength& kept) noexcept;
    [[nodiscard]] bool has_started() const noexcept { return !states_.empty(); }

    // The frames of the file. Gives Prepare::failed when the first page or the
    // last one is more than `most_bytes` bytes from its end of the file.
    [[nodiscard]] std::expected<std::uint64_t, Prepare>
    length(const StreamFile& file, std::uint64_t most_bytes = no_limit) noexcept;
    // After length(): what it found, or that it gave up, for the later plays.
    [[nodiscard]] VorbisLength found() const noexcept {
        return {
            .file_size = file_size_,
            .serial = file_serial_,
            .base = base_,
            .frame_count = frame_count_,
            .data_end = data_end_,
            .cut = cut_,
            .gave_up = gave_up_,
        };
    }
    // length() failed because the pages are too far from the ends of the file,
    // for this play or for an earlier one, and not because of a failed read.
    [[nodiscard]] bool gave_up() const noexcept { return gave_up_; }

    // The end of the last whole page, which has the last of these frames.
    [[nodiscard]] std::uint64_t data_end() const noexcept { return data_end_; }

    // The file has no last page: its decoder gives some frames after the frames
    // of length().
    [[nodiscard]] bool cut() const noexcept { return cut_; }

    // The place for a decode from `frame`, which must be in the file. Puts the
    // state of the decoder there into `out_state`, unless that is empty.
    [[nodiscard]] std::expected<StreamPlace, Prepare>
    find(const StreamFile& file, std::uint64_t frame, std::span<std::byte> out_state) noexcept;

    // The ring has other bytes now: the search reads the ones that it needs
    // again.
    void forget_ring() noexcept { window_.start(0); }

  private:
    enum class Step : std::uint8_t { first_page, last_page, begin, near, walk };

    // The first page of the stream in `bytes` in which a packet ends and,
    // for `fresh`, that starts with a packet: gives its offset, or npos.
    [[nodiscard]] std::size_t find_page(std::string_view bytes, bool fresh,
                                        std::int64_t& position) const noexcept;
    [[nodiscard]] std::expected<void, Prepare> count_first_page(const StreamFile& file,
                                                                std::uint64_t most_bytes) noexcept;
    // Reads the header of the page at page_offset_, unless it is read.
    [[nodiscard]] std::expected<void, Prepare> open_page(const StreamFile& file) noexcept;
    [[nodiscard]] std::expected<void, Prepare> find_last_page(const StreamFile& file,
                                                              std::uint64_t most_bytes) noexcept;
    // Moves low_ near the last page that ends at or before `frame`.
    [[nodiscard]] std::expected<void, Prepare> go_near(const StreamFile& file,
                                                       std::uint64_t frame) noexcept;
    // find(), up to its result.
    [[nodiscard]] std::expected<StreamPlace, Prepare>
    walk_to(const StreamFile& file, std::uint64_t frame, std::span<std::byte> out_state) noexcept;
    // Puts the decoder at low_offset_, for the walk to the frame.
    [[nodiscard]] std::expected<void, Prepare> start_walk(const StreamFile& file) noexcept;
    // count_first_page(): adds the packet, which ended.
    void count_packet(const codec::VorbisPacket& packet) noexcept;
    // Moves the decoder over the packet at offset_.
    [[nodiscard]] std::expected<codec::VorbisPacket, Prepare>
    skip_packet(const StreamFile& file) noexcept;
    [[nodiscard]] std::span<std::byte> state(std::size_t index) const noexcept;

    StreamWindow window_;
    codec::VorbisDecoder decoder_;
    std::span<std::byte> states_;
    Step step_ = Step::first_page;

    // The size of the file, and the serial number of its first page: another
    // file has other ones.
    std::uint64_t file_size_ = 0;
    std::uint32_t file_serial_ = 0;

    // The serial number of the stream, and the position of its first frame.
    std::uint32_t serial_ = 0;
    std::int64_t base_ = 0;
    std::uint64_t frame_count_ = 0;
    std::uint64_t data_end_ = 0;
    bool cut_ = false;
    bool gave_up_ = false;

    // The packet that comes next, the bytes that it needs, and the page that
    // the walk is in (its end is 0 until its header is read).
    std::uint64_t offset_ = 0;
    std::size_t needed_ = 1;
    std::uint64_t page_offset_ = 0;
    std::uint64_t page_end_ = 0;
    std::int64_t page_position_ = 0;
    bool last_page_ = false;
    // count_first_page(): the frame of the decoder at the middle of the last
    // packet that ended, its frames after that, and the packet that ends in a
    // later page.
    std::int64_t middle_ = 0;
    std::int64_t early_ = 0;
    codec::VorbisPacket open_packet_;
    // find_last_page(): the end of the bytes that have no page yet.
    std::uint64_t scan_end_ = 0;

    // go_near(): the frame is after the last packet that ends in the page at
    // low_offset_ (or that is the start of the audio), and low_frame_ is the
    // position of that page. The first page that starts at high_offset_ or
    // later ends near the frame or after it.
    std::uint64_t low_offset_ = 0;
    std::uint64_t low_frame_ = 0;
    std::uint64_t high_offset_ = 0;
    std::uint64_t high_frame_ = 0;
    std::uint32_t probes_ = 0;

    // find(): the first frame of the packet at offset_, once it is known, and
    // the packet before it.
    bool known_ = false;
    std::uint64_t position_ = 0;
    struct Before {
        bool exists = false;
        std::uint64_t offset = 0;
        std::uint64_t frames = 0;
        std::uint64_t early = 0;
    };
    Before before_;
    // The state in states_ of the packet before.
    std::size_t before_state_ = 0;
};

} // namespace rakit::audio
