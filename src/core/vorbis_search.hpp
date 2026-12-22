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
#include <span>
#include <string_view>

namespace rakit::audio {

// A place where a decoder can go on: the byte of a packet and the frames to
// drop from there. The decoder needs its state at that place too.
struct VorbisPlace {
    std::uint64_t offset = 0;
    std::uint64_t skip = 0;
    // The byte after the packet that has the frame.
    std::uint64_t end = 0;
};

// The search of one stream, on the game thread. Each function gives
// Prepare::wait while the host reads: call it again with the same values, and
// no other function, until it gives a result. Call length() first. The search
// uses the decoder of the stream, and leaves it at any place.
class VorbisSearch {
  public:
    // `states` is memory for two decoder states, each of
    // codec::VorbisDecoder::state_size() bytes. The ring has the first
    // `ring_bytes` bytes of the file.
    void start(const codec::VorbisDecoder& decoder, std::span<std::byte> states,
               std::size_t ring_bytes) noexcept;

    // The frames of the file.
    [[nodiscard]] std::expected<std::uint64_t, Prepare> length(const StreamFile& file) noexcept;

    // The end of the last whole page, which has the last of these frames.
    [[nodiscard]] std::uint64_t data_end() const noexcept { return data_end_; }

    // The file has no last page: its decoder gives some frames after the frames
    // of length().
    [[nodiscard]] bool cut() const noexcept { return cut_; }

    // The place for a decode from `frame`, which must be in the file. Puts the
    // state of the decoder there into `out_state`, unless that is empty.
    [[nodiscard]] std::expected<VorbisPlace, Prepare>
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
    [[nodiscard]] std::expected<void, Prepare> count_first_page(const StreamFile& file) noexcept;
    // Reads the header of the page at page_offset_, unless it is read.
    [[nodiscard]] std::expected<void, Prepare> open_page(const StreamFile& file) noexcept;
    [[nodiscard]] std::expected<void, Prepare> find_last_page(const StreamFile& file) noexcept;
    // Moves low_ near the last page that ends at or before `frame`.
    [[nodiscard]] std::expected<void, Prepare> go_near(const StreamFile& file,
                                                       std::uint64_t frame) noexcept;
    // find(), up to its result.
    [[nodiscard]] std::expected<VorbisPlace, Prepare>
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

    // The serial number of the stream, and the position of its first frame.
    std::uint32_t serial_ = 0;
    std::int64_t base_ = 0;
    std::uint64_t frame_count_ = 0;
    std::uint64_t data_end_ = 0;
    bool cut_ = false;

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
