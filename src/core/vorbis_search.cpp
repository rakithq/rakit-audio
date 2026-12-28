#include "core/vorbis_search.hpp"

#include "codec/ogg_page.hpp"
#include "codec/vorbis.hpp"
#include "core/prepare.hpp"
#include "core/stream_ring.hpp"
#include "core/stream_window.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

namespace rakit::audio {

void VorbisSearch::start(const codec::VorbisDecoder& decoder, std::span<std::byte> states,
                         std::string_view front, std::uint64_t file_size,
                         const VorbisLength& kept) noexcept {
    *this = VorbisSearch();
    decoder_ = decoder;
    states_ = states;
    window_.start(front.size());
    decoder_.restart();
    offset_ = decoder_.header_size();
    page_offset_ = offset_;
    file_size_ = file_size;
    if (const std::optional<codec::OggPage> page = codec::read_ogg_page(front)) {
        file_serial_ = page->serial;
    }
    if (kept.file_size != file_size || kept.serial != file_serial_) {
        return;
    }
    gave_up_ = kept.gave_up;
    if (!gave_up_) {
        serial_ = kept.serial;
        base_ = kept.base;
        frame_count_ = kept.frame_count;
        data_end_ = kept.data_end;
        cut_ = kept.cut;
        step_ = Step::begin;
    }
}

std::span<std::byte> VorbisSearch::state(std::size_t index) const noexcept {
    return states_.subspan(index * codec::VorbisDecoder::state_size(),
                           codec::VorbisDecoder::state_size());
}

std::expected<codec::VorbisPacket, Prepare>
VorbisSearch::skip_packet(const StreamFile& file) noexcept {
    for (;;) {
        const std::expected<std::string_view, Prepare> bytes = window_.get(file, offset_, needed_);
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        const codec::VorbisPacket packet = decoder_.skip(*bytes);
        if (packet.bytes_used > 0) {
            offset_ += packet.bytes_used;
            needed_ = 1;
            return packet;
        }
        if (offset_ + bytes->size() >= file.size) {
            // The last packet is not complete.
            return packet;
        }
        needed_ = bytes->size() + 1;
    }
}

std::expected<void, Prepare> VorbisSearch::open_page(const StreamFile& file) noexcept {
    if (page_end_ > 0) {
        return {};
    }
    const std::expected<std::string_view, Prepare> bytes =
        window_.get(file, page_offset_, codec::max_ogg_page_header_size);
    if (!bytes) {
        return std::unexpected(bytes.error());
    }
    const std::optional<codec::OggPage> page = codec::read_ogg_page(*bytes);
    const std::size_t size = codec::ogg_page_size(*bytes);
    if (!page || size == 0) {
        return std::unexpected(Prepare::failed);
    }
    serial_ = page->serial;
    page_position_ = page->position;
    last_page_ = page->last;
    page_end_ = page_offset_ + size;
    if (offset_ <= page_end_) {
        count_packet(open_packet_);
        open_packet_ = codec::VorbisPacket();
    }
    return {};
}

std::expected<void, Prepare> VorbisSearch::count_first_page(const StreamFile& file,
                                                            std::uint64_t most_bytes) noexcept {
    // The frames that the decoder gives start at 0, and the positions of the
    // pages can start at another number. The first page in which a packet
    // ends tells the difference.
    for (;;) {
        if (const std::expected<void, Prepare> opened = open_page(file); !opened) {
            return opened;
        }
        while (offset_ < page_end_) {
            const std::expected<codec::VorbisPacket, Prepare> packet = skip_packet(file);
            if (!packet) {
                return std::unexpected(packet.error());
            }
            if (packet->bytes_used == 0) {
                break;
            }
            if (offset_ <= page_end_) {
                count_packet(*packet);
            } else {
                open_packet_ = *packet;
            }
        }
        if (page_position_ != codec::OggPage::no_position) {
            // A last page can end before the end of its last packet, so it
            // does not tell the first frame.
            base_ = last_page_ ? 0 : page_position_ - middle_;
            return {};
        }
        page_offset_ = page_end_;
        page_end_ = 0;
        if (page_offset_ - decoder_.header_size() > most_bytes) {
            gave_up_ = true;
            return std::unexpected(Prepare::failed);
        }
    }
}

void VorbisSearch::count_packet(const codec::VorbisPacket& packet) noexcept {
    middle_ += early_ + packet.frame_count - packet.early_frames;
    early_ = packet.early_frames;
}

std::size_t VorbisSearch::find_page(std::string_view bytes, bool fresh,
                                    std::int64_t& position) const noexcept {
    for (std::size_t offset = bytes.find("OggS"); offset != std::string_view::npos;
         offset = bytes.find("OggS", offset + 1)) {
        const std::optional<codec::OggPage> page = codec::read_ogg_page(bytes.substr(offset));
        if (page && page->serial == serial_ && page->position != codec::OggPage::no_position &&
            !(fresh && page->continued)) {
            position = page->position;
            return offset;
        }
    }
    return std::string_view::npos;
}

std::expected<void, Prepare> VorbisSearch::find_last_page(const StreamFile& file,
                                                          std::uint64_t most_bytes) noexcept {
    const std::uint64_t first = decoder_.header_size();
    for (;;) {
        const std::uint64_t part =
            std::min<std::uint64_t>(file.slot->block_size, scan_end_ - first);
        const std::uint64_t start = scan_end_ - part;
        const std::expected<std::string_view, Prepare> bytes =
            window_.get(file, start, static_cast<std::size_t>(part));
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        std::string_view rest = bytes->substr(0, static_cast<std::size_t>(part));
        std::int64_t last = codec::OggPage::no_position;
        for (;;) {
            std::int64_t position = 0;
            const std::size_t found = find_page(rest, false, position);
            if (found == std::string_view::npos) {
                break;
            }
            // A file that is cut can have a last page that is not whole.
            const std::size_t size = codec::ogg_page_size(rest.substr(found));
            const std::uint64_t end = start + (part - rest.size()) + found + size;
            if (size > 0 && end <= file.size) {
                last = position;
                data_end_ = end;
                const std::optional<codec::OggPage> page = codec::read_ogg_page(rest.substr(found));
                cut_ = !page || !page->last;
            }
            rest.remove_prefix(found + 1);
        }
        if (last != codec::OggPage::no_position) {
            if (last <= base_) {
                return std::unexpected(Prepare::failed);
            }
            frame_count_ = static_cast<std::uint64_t>(last - base_);
            return {};
        }
        if (start == first || file.size - start > most_bytes) {
            gave_up_ = true;
            return std::unexpected(Prepare::failed);
        }
        // A page header can go over the start of this part.
        scan_end_ = std::min(start + codec::max_ogg_page_header_size, scan_end_ - 1);
    }
}

std::expected<std::uint64_t, Prepare> VorbisSearch::length(const StreamFile& file,
                                                           std::uint64_t most_bytes) noexcept {
    if (gave_up_ && most_bytes != no_limit) {
        // An earlier play looked there.
        return std::unexpected(Prepare::failed);
    }
    if (step_ == Step::first_page) {
        if (const std::expected<void, Prepare> counted = count_first_page(file, most_bytes);
            !counted) {
            return std::unexpected(counted.error());
        }
        step_ = Step::last_page;
        scan_end_ = file.size;
    }
    if (step_ == Step::last_page) {
        if (const std::expected<void, Prepare> found = find_last_page(file, most_bytes); !found) {
            return std::unexpected(found.error());
        }
        step_ = Step::begin;
        gave_up_ = false;
    }
    return frame_count_;
}

std::expected<void, Prepare> VorbisSearch::go_near(const StreamFile& file,
                                                   std::uint64_t frame) noexcept {
    if (step_ == Step::begin) {
        low_offset_ = decoder_.header_size();
        low_frame_ = 0;
        high_offset_ = data_end_;
        high_frame_ = frame_count_;
        probes_ = 0;
        step_ = Step::near;
    }
    // A walk over two blocks costs no more than one more read.
    const std::uint64_t block = file.slot->block_size;
    while (high_offset_ - low_offset_ > 2 * block) {
        // The place of the frame when all pages have the same bit rate. A file
        // whose bit rate changes a lot also gets some steps to the middle.
        constexpr std::uint32_t straight_probes = 4;
        const std::uint64_t bytes = high_offset_ - low_offset_;
        std::uint64_t probe = low_offset_ + (bytes / 2);
        if (probes_ < straight_probes || probes_ % 2 == 0) {
            const double part =
                static_cast<double>(frame - std::min(frame, low_frame_)) /
                static_cast<double>(std::max<std::uint64_t>(high_frame_ - low_frame_, 1));
            const std::uint64_t place =
                low_offset_ +
                static_cast<std::uint64_t>(std::min(part, 1.0) * static_cast<double>(bytes));
            probe =
                std::clamp(place - std::min(place, block / 2), low_offset_ + 1, high_offset_ - 1);
        }
        const std::expected<std::string_view, Prepare> read =
            window_.get(file, probe, static_cast<std::size_t>(block));
        if (!read) {
            return std::unexpected(read.error());
        }
        ++probes_;
        std::int64_t position = 0;
        const std::size_t found = find_page(*read, true, position);
        if (found == std::string_view::npos || probe + found >= high_offset_) {
            high_offset_ = probe;
            continue;
        }
        const auto end = static_cast<std::uint64_t>(std::max<std::int64_t>(position - base_, 0));
        // The decoder can be some frames after the position of the page.
        if (end + codec::max_early_frames <= frame) {
            low_offset_ = probe + found;
            low_frame_ = end;
        } else {
            high_offset_ = probe;
            high_frame_ = end;
        }
    }
    return {};
}

std::expected<void, Prepare> VorbisSearch::start_walk(const StreamFile& file) noexcept {
    const std::expected<std::string_view, Prepare> bytes =
        window_.get(file, low_offset_, codec::max_ogg_page_header_size);
    if (!bytes) {
        return std::unexpected(bytes.error());
    }
    decoder_.restart();
    offset_ = low_offset_;
    needed_ = 1;
    page_end_ = low_offset_ + codec::ogg_page_size(*bytes);
    position_ = 0;
    before_ = Before();
    // From the start of the audio, the decoder counts from frame 0. Else
    // the end of the page tells the frame of the next packet.
    known_ = low_offset_ == decoder_.header_size();
    if (!known_) {
        decoder_.start_at_page();
    }
    return {};
}

std::expected<StreamPlace, Prepare> VorbisSearch::find(const StreamFile& file, std::uint64_t frame,
                                                       std::span<std::byte> out_state) noexcept {
    const std::expected<StreamPlace, Prepare> place = walk_to(file, frame, out_state);
    if (place || place.error() == Prepare::failed) {
        // The next search starts from the header.
        step_ = Step::begin;
    }
    return place;
}

std::expected<StreamPlace, Prepare> VorbisSearch::walk_to(const StreamFile& file,
                                                          std::uint64_t frame,
                                                          std::span<std::byte> out_state) noexcept {
    if (step_ != Step::walk) {
        if (const std::expected<void, Prepare> near = go_near(file, frame); !near) {
            return std::unexpected(near.error());
        }
        if (const std::expected<void, Prepare> started = start_walk(file); !started) {
            return std::unexpected(started.error());
        }
        step_ = Step::walk;
    }
    for (;;) {
        // The state before the packet at offset_. skip_packet() changes the
        // decoder only when it has the whole packet.
        const std::size_t here = 1 - before_state_;
        decoder_.save(state(here));
        const std::uint64_t offset = offset_;
        const std::expected<codec::VorbisPacket, Prepare> packet = skip_packet(file);
        if (!packet) {
            return std::unexpected(packet.error());
        }
        if (packet->bytes_used == 0) {
            return std::unexpected(Prepare::failed);
        }
        if (!known_ && offset_ > page_end_) {
            // The packet is the first one that ends after the page.
            known_ = true;
            position_ = low_frame_ + before_.early;
        }
        if (known_ && position_ + packet->frame_count > frame) {
            // A packet needs the one before it: decode that one too.
            StreamPlace place{.offset = offset, .skip = frame - position_, .end = offset_};
            std::size_t from = here;
            if (before_.exists) {
                place.offset = before_.offset;
                place.skip += before_.frames;
                from = before_state_;
            }
            if (!out_state.empty()) {
                std::ranges::copy(state(from), out_state.begin());
            }
            return place;
        }
        position_ += packet->frame_count;
        if (!known_ && offset_ == page_end_) {
            known_ = true;
            position_ = low_frame_ + packet->early_frames;
        }
        before_ = Before{
            .exists = true,
            .offset = offset,
            .frames = packet->frame_count,
            .early = packet->early_frames,
        };
        before_state_ = here;
    }
}

} // namespace rakit::audio
