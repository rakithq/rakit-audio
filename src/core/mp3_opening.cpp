#include "core/mp3_opening.hpp"

#include "codec/mp3_frames.hpp"
#include "codec/mp3_stream.hpp"
#include "core/prepare.hpp"
#include "core/stream_ring.hpp"
#include "core/stream_window.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

namespace rakit::audio {

void Mp3Opening::start(bool is_mp3) noexcept {
    is_mp3_ = is_mp3;
    step_ = is_mp3 ? Step::tags : Step::scan;
}

std::unexpected<Prepare> Mp3Opening::want_ring(std::uint64_t offset) noexcept {
    ring_offset_ = offset;
    needs_new_ring_ = true;
    return std::unexpected(Prepare::wait);
}

Mp3Opening::Bytes Mp3Opening::without_end_tags(std::string_view ring,
                                               std::uint64_t file_size) const noexcept {
    const std::uint64_t end = ring_offset_ + ring.size();
    Bytes result{.bytes = ring, .end = end, .has_end = end == file_size};
    while (result.has_end) {
        const std::uint64_t tag = codec::mp3_tag_after(result.bytes);
        if (tag == 0 || tag > result.bytes.size()) {
            break;
        }
        result.bytes.remove_suffix(static_cast<std::size_t>(tag));
        result.end -= tag;
    }
    return result;
}

std::expected<void, Prepare> Mp3Opening::run(const StreamFile& file,
                                             std::string_view ring) noexcept {
    const std::size_t ring_size = std::size_t{file.slot->block_size} * file.slot->blocks.size();
    if (needs_new_ring_ || (ring_offset_ + ring.size() < file.size && ring.size() < ring_size)) {
        // The voice also starts with a full ring.
        return std::unexpected(Prepare::wait);
    }
    const Bytes bytes = without_end_tags(ring, file.size);
    if (step_ == Step::tags) {
        if (const std::expected<void, Prepare> passed = pass_tags(bytes, file.size); !passed) {
            return passed;
        }
        step_ = Step::first_frame;
    }
    if (step_ != Step::end_tags) {
        if (const std::expected<void, Prepare> found = find_audio(bytes); !found) {
            return found;
        }
        knows_all_ = bytes.has_end;
        audio_end_ = bytes.has_end ? bytes.end : file.size;
        step_ = Step::end_tags;
    }
    return knows_all_ ? std::expected<void, Prepare>() : find_end(file);
}

std::expected<void, Prepare> Mp3Opening::pass_tags(const Bytes& ring,
                                                   std::uint64_t file_size) noexcept {
    for (;;) {
        if (!ring.has_end && offset_ + codec::mp3_first_frame_bytes > ring.end) {
            // The tag goes on after the ring: do not read it.
            return want_ring(offset_);
        }
        const auto place = static_cast<std::size_t>(offset_ - ring_offset_);
        const std::uint64_t tag = codec::mp3_tag_before(ring.bytes.substr(place));
        const std::uint64_t file_end = ring.has_end ? ring.end : file_size;
        if (tag == 0 || tag > file_end - offset_) {
            return {};
        }
        offset_ += tag;
    }
}

std::expected<void, Prepare> Mp3Opening::find_audio(const Bytes& ring) noexcept {
    const auto place = static_cast<std::size_t>(offset_ - ring_offset_);
    const std::optional<codec::Mp3Start> found =
        codec::find_mp3_start(ring.bytes, place, ring.has_end);
    if (step_ == Step::first_frame && offset_ > 0) {
        // Some files have zeros between a tag and the audio. After other bytes, the
        // size of the tag is wrong, and the audio can start before its end.
        constexpr std::string_view zero("\0", 1);
        if (!found || ring.bytes.find_first_not_of(zero, place) < found->first) {
            constexpr std::uint64_t smallest_tag = 10;
            step_ = Step::scan;
            offset_ = smallest_tag;
            return want_ring(0);
        }
    }
    if (!found) {
        if (!ring.has_end && is_mp3_) {
            step_ = Step::scan;
            offset_ = ring.end - codec::mp3_first_frame_bytes;
            return want_ring(offset_);
        }
        return std::unexpected(Prepare::failed);
    }
    constexpr std::size_t least_bytes = codec::mp3_first_frame_bytes + codec::mp3_step_bytes;
    if (!ring.has_end && ring.bytes.size() - found->first < least_bytes) {
        // The header of the encoder and the first frames come after the ring.
        step_ = Step::scan;
        offset_ = ring_offset_ + found->first;
        return want_ring(offset_);
    }
    audio_ = *found;
    audio_.first += static_cast<std::size_t>(ring_offset_);
    audio_.audio += static_cast<std::size_t>(ring_offset_);
    return {};
}

std::expected<void, Prepare> Mp3Opening::find_end(const StreamFile& file) noexcept {
    if (audio_.fits_end(file.size)) {
        return {};
    }
    StreamFile rest = file;
    rest.size = audio_end_;
    // Broken tags can be small and many.
    constexpr std::uint32_t max_tags = 64;
    for (; end_tags_seen_ < max_tags; ++end_tags_seen_) {
        const std::uint64_t size =
            std::min<std::uint64_t>(codec::mp3_tag_end_size, audio_end_ - audio_.audio);
        const std::expected<std::string_view, Prepare> bytes =
            end_window_.get(rest, audio_end_ - size, static_cast<std::size_t>(size));
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        const std::uint64_t tag = codec::mp3_tag_after(*bytes);
        if (tag == 0 || tag > audio_end_ - audio_.audio) {
            break;
        }
        audio_end_ -= tag;
        rest.size = audio_end_;
    }
    return {};
}

} // namespace rakit::audio
