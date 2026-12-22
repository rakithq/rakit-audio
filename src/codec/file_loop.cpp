#include "codec/file_loop.hpp"

#include "codec/riff.hpp"
#include "codec/vorbis.hpp"
#include "codec/wav_markers.hpp"
#include "core/loop_points.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace rakit::audio::codec {
namespace {

// The numbers of a "smpl" chunk before its loops, and the bytes of one loop.
constexpr std::size_t loop_count_offset = 28;
constexpr std::size_t first_loop_offset = 36;
constexpr std::size_t loop_size = 24;
constexpr std::size_t loop_type_offset = 4;
constexpr std::size_t loop_start_offset = 8;
constexpr std::size_t loop_end_offset = 12;
constexpr std::uint32_t forward_loop = 0;

// Reads the second packet of an Ogg file, which has the comments, over the
// bounds of its pages.
class CommentPacket {
  public:
    explicit CommentPacket(std::string_view bytes) noexcept : bytes_(bytes) {
        // The first packet ends at its first segment that is not full.
        while (next_segment() && segment_size_ == full_segment) {
        }
        segment_ = {};
        segment_size_ = full_segment;
    }

    // Reads the next bytes of the packet into `out`, or only moves over
    // `count` bytes. Gives false when the packet or the bytes end before.
    [[nodiscard]] bool read(std::span<char> out) noexcept {
        return each_part(out.size(), [&out](std::string_view part) noexcept {
            std::ranges::copy(part, out.begin());
            out = out.subspan(part.size());
        });
    }
    [[nodiscard]] bool skip(std::size_t count) noexcept {
        return each_part(count, [](std::string_view) noexcept {});
    }

    [[nodiscard]] std::optional<std::uint32_t> read_size() noexcept {
        std::array<char, 4> size{};
        if (!read(size)) {
            return std::nullopt;
        }
        return read_u32(std::string_view(size.data(), size.size()), 0);
    }

  private:
    static constexpr std::size_t full_segment = 255;
    static constexpr std::size_t page_header_size = 27;
    static constexpr std::size_t segment_count_offset = 26;

    template <class Use> bool each_part(std::size_t count, const Use& use) noexcept {
        while (count > 0) {
            if (segment_.empty()) {
                // A segment that is not full is the end of the packet.
                if (segment_size_ < full_segment || !next_segment()) {
                    return false;
                }
                continue;
            }
            const std::string_view part = segment_.substr(0, count);
            use(part);
            segment_.remove_prefix(part.size());
            count -= part.size();
        }
        return true;
    }

    // Goes to the next segment of the file.
    [[nodiscard]] bool next_segment() noexcept {
        while (sizes_.empty()) {
            if (bytes_.size() < page_header_size || !is_ogg(bytes_)) {
                return false;
            }
            const std::size_t count = static_cast<unsigned char>(bytes_[segment_count_offset]);
            bytes_.remove_prefix(page_header_size);
            if (bytes_.size() < count) {
                return false;
            }
            sizes_ = bytes_.substr(0, count);
            bytes_.remove_prefix(count);
        }
        segment_size_ = static_cast<unsigned char>(sizes_.front());
        sizes_.remove_prefix(1);
        if (bytes_.size() < segment_size_) {
            return false;
        }
        segment_ = bytes_.substr(0, segment_size_);
        bytes_.remove_prefix(segment_size_);
        return true;
    }

    // The bytes after the current segment.
    std::string_view bytes_;
    // The sizes of the next segments of the page.
    std::string_view sizes_;
    // The rest of the current segment, and its full size.
    std::string_view segment_;
    std::size_t segment_size_ = 0;
};

// The value of the comment `comment` when its name is `name`, in upper case,
// and the value is a frame number.
std::optional<std::uint64_t> frame_value(std::string_view comment, std::string_view name) noexcept {
    if (comment.size() <= name.size() + 1 || comment[name.size()] != '=') {
        return std::nullopt;
    }
    const bool same = std::ranges::equal(
        comment.substr(0, name.size()), name, [](char letter, char wanted) noexcept {
            constexpr char case_distance = 'a' - 'A';
            return letter == wanted || letter == static_cast<char>(wanted + case_distance);
        });
    if (!same) {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    for (const char digit : comment.substr(name.size() + 1)) {
        constexpr std::uint64_t base = 10;
        // No sound has so many frames, and the sum of two such numbers fits.
        constexpr std::uint64_t largest = std::uint64_t{1} << 53U;
        if (digit < '0' || digit > '9') {
            return std::nullopt;
        }
        value = (value * base) + static_cast<std::uint64_t>(digit - '0');
        if (value > largest) {
            return std::nullopt;
        }
    }
    return value;
}

} // namespace

LoopPoints read_smpl_loop(std::string_view body) noexcept {
    if (body.size() < first_loop_offset) {
        return {};
    }
    const std::size_t count = std::min<std::size_t>(read_u32(body, loop_count_offset),
                                                    (body.size() - first_loop_offset) / loop_size);
    for (std::size_t index = 0; index < count; ++index) {
        const std::string_view loop =
            body.substr(first_loop_offset + (index * loop_size), loop_size);
        if (read_u32(loop, loop_type_offset) != forward_loop) {
            continue;
        }
        // The chunk gives the last frame of the loop. Some tools write 0 to 0
        // for no loop.
        const std::uint64_t start = read_u32(loop, loop_start_offset);
        const std::uint64_t last = read_u32(loop, loop_end_offset);
        return {.start = start, .end = last > 0 ? last + 1 : 0};
    }
    return {};
}

LoopPoints read_vorbis_loop(std::string_view bytes) noexcept {
    // The packet type and "vorbis".
    constexpr std::size_t packet_header_size = 7;
    // The longest comment that can be one of the three, with a number that
    // has zeros in front.
    constexpr std::size_t longest_comment = 48;
    CommentPacket packet(bytes);
    if (!packet.skip(packet_header_size)) {
        return {};
    }
    const std::optional<std::uint32_t> vendor_size = packet.read_size();
    if (!vendor_size || !packet.skip(*vendor_size)) {
        return {};
    }
    const std::uint32_t count = packet.read_size().value_or(0);
    std::optional<std::uint64_t> start;
    std::optional<std::uint64_t> length;
    std::optional<std::uint64_t> end;
    for (std::uint32_t index = 0; index < count; ++index) {
        const std::optional<std::uint32_t> size = packet.read_size();
        if (!size) {
            break;
        }
        std::array<char, longest_comment> memory{};
        const std::span<char> text =
            std::span(memory).first(std::min<std::size_t>(*size, memory.size()));
        if (!packet.read(text) || !packet.skip(*size - text.size())) {
            break;
        }
        if (*size > memory.size()) {
            continue;
        }
        const std::string_view comment(text.data(), text.size());
        start = start ? start : frame_value(comment, "LOOPSTART");
        length = length ? length : frame_value(comment, "LOOPLENGTH");
        end = end ? end : frame_value(comment, "LOOPEND");
    }
    LoopPoints points{.start = start.value_or(0)};
    if (const std::uint64_t frames = length.value_or(0); frames > 0) {
        points.end = points.start + frames;
    } else {
        points.end = end.value_or(0);
    }
    return points;
}

LoopPoints read_file_loop(std::string_view bytes) noexcept {
    if (is_vorbis_file(bytes)) {
        return read_vorbis_loop(bytes);
    }
    if (!bytes.starts_with("RIFF")) {
        return {};
    }
    WavMarkerChunks chunks;
    find_wav_file_marker_chunks(bytes, chunks);
    return read_smpl_loop(chunks.loops);
}

} // namespace rakit::audio::codec
