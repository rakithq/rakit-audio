#include "codec/vorbis_file.hpp"

#include "codec/vorbis.hpp"
#include "codec/vorbis_stb.h"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <limits>
#include <span>
#include <string_view>
#include <utility>

namespace rakit::audio::codec {
namespace {

// The frames between two seek points. A seek moves over the packets from the
// point to its frame, so this limits its cost; a page of libvorbis has about
// this many frames anyway.
constexpr std::uint64_t min_point_distance = 4096;

// The state of a decoder, with the alignment of work memory.
std::size_t aligned_state_size() noexcept {
    return vorbis_memory_units(rakit_audio_vorbis_state_size()) * sizeof(VorbisMemoryUnit);
}

std::unexpected<VorbisFailure> no_memory(Error error) noexcept {
    return std::unexpected(VorbisFailure{.error = error, .message = {}});
}

// Calls `use(part)` for each part of the identification header and of the
// setup header of an Ogg Vorbis file: the first and the third packet. Gives
// false when the bytes end before them or are not pages.
template <class Use> bool each_header_part(std::string_view bytes, const Use& use) noexcept {
    constexpr std::size_t segment_count_offset = 26;
    constexpr std::size_t page_header_size = 27;
    constexpr std::size_t full_segment = 255;
    constexpr int last_header = 2;
    int packet = 0;
    while (bytes.size() >= page_header_size && is_ogg(bytes)) {
        const auto segments =
            static_cast<std::size_t>(static_cast<unsigned char>(bytes[segment_count_offset]));
        if (bytes.size() < page_header_size + segments) {
            return false;
        }
        const std::string_view sizes = bytes.substr(page_header_size, segments);
        bytes.remove_prefix(page_header_size + segments);
        for (const char value : sizes) {
            const auto size = static_cast<std::size_t>(static_cast<unsigned char>(value));
            if (bytes.size() < size) {
                return false;
            }
            // The second header has only comments.
            if (packet != 1) {
                use(bytes.substr(0, size));
            }
            bytes.remove_prefix(size);
            if (size < full_segment && packet++ == last_header) {
                return true;
            }
        }
    }
    return false;
}

const unsigned char* unsigned_bytes(std::string_view bytes) noexcept {
    return reinterpret_cast<const unsigned char*>(bytes.data());
}

// At most the largest int, the size type of stb_vorbis. A packet is much
// smaller, so a step never needs more.
int clamp_size(std::size_t size) noexcept {
    constexpr auto largest = static_cast<std::size_t>(std::numeric_limits<int>::max());
    return static_cast<int>(std::min(size, largest));
}

// Moves the decoder `state` on over the packet at `offset`. Gives false at
// the end of the file.
bool skip_packet(void* state, std::string_view bytes, std::size_t& offset,
                 std::uint64_t& frames) noexcept {
    const std::string_view rest = bytes.substr(offset);
    int skipped = 0;
    int early = 0;
    const int used = rakit_audio_vorbis_skip(state, unsigned_bytes(rest), clamp_size(rest.size()),
                                             &skipped, &early);
    frames = static_cast<std::uint64_t>(std::max(skipped, 0));
    offset += static_cast<std::size_t>(std::max(used, 0));
    return used > 0;
}

} // namespace

VorbisSetup::~VorbisSetup() {
    if (memory_ != nullptr) {
        allocator_.deallocate_array(memory_, unit_count_, tag_);
    }
}

VorbisSetup::VorbisSetup(VorbisSetup&& other) noexcept
    : allocator_(other.allocator_), tag_(other.tag_),
      memory_(std::exchange(other.memory_, nullptr)), unit_count_(other.unit_count_),
      state_(std::exchange(other.state_, nullptr)), headers_(std::exchange(other.headers_, {})) {}

VorbisSetup& VorbisSetup::operator=(VorbisSetup&& other) noexcept {
    std::swap(allocator_, other.allocator_);
    std::swap(tag_, other.tag_);
    std::swap(memory_, other.memory_);
    std::swap(unit_count_, other.unit_count_);
    std::swap(state_, other.state_);
    std::swap(headers_, other.headers_);
    return *this;
}

std::expected<VorbisSetup, VorbisFailure> VorbisSetup::make(std::string_view bytes,
                                                            std::size_t memory_size,
                                                            const HostAllocator& allocator,
                                                            rkau_memory_tag tag) noexcept {
    std::size_t header_size = 0;
    // Headers that are not complete make the open below fail.
    static_cast<void>(each_header_part(
        bytes, [&](std::string_view part) noexcept { header_size += part.size(); }));
    const std::size_t work_units = vorbis_memory_units(memory_size);
    VorbisSetup setup;
    setup.allocator_ = allocator;
    setup.tag_ = tag;
    setup.unit_count_ = work_units + vorbis_memory_units(header_size);
    const std::expected<VorbisMemoryUnit*, Error> memory =
        allocator.allocate_array<VorbisMemoryUnit>(setup.unit_count_, tag);
    if (!memory) {
        return no_memory(memory.error());
    }
    setup.memory_ = *memory;
    const std::expected<VorbisDecoder, VorbisFailure> decoder =
        VorbisDecoder::open(std::span(reinterpret_cast<std::byte*>(setup.memory_),
                                      work_units * sizeof(VorbisMemoryUnit)),
                            bytes);
    if (!decoder) {
        return std::unexpected(decoder.error());
    }
    setup.state_ = decoder->state();
    char* headers = reinterpret_cast<char*>(setup.memory_ + work_units);
    setup.headers_ = std::string_view(headers, header_size);
    static_cast<void>(each_header_part(bytes, [&headers](std::string_view part) noexcept {
        std::memcpy(headers, part.data(), part.size());
        headers += part.size();
    }));
    return setup;
}

bool VorbisSetup::fits(std::string_view bytes) const noexcept {
    std::string_view rest = headers_;
    bool same = true;
    const bool complete = each_header_part(bytes, [&](std::string_view part) noexcept {
        same = same && rest.starts_with(part);
        rest.remove_prefix(std::min(part.size(), rest.size()));
    });
    return complete && same && rest.empty();
}

VorbisFile::~VorbisFile() {
    if (memory_ != nullptr) {
        allocator_.deallocate_array(memory_, unit_count_, tag_);
    }
}

VorbisFile::VorbisFile(VorbisFile&& other) noexcept : VorbisFile() {
    *this = std::move(other);
}

VorbisFile& VorbisFile::operator=(VorbisFile&& other) noexcept {
    std::swap(allocator_, other.allocator_);
    std::swap(tag_, other.tag_);
    std::swap(memory_, other.memory_);
    std::swap(unit_count_, other.unit_count_);
    std::swap(point_count_, other.point_count_);
    std::swap(bytes_, other.bytes_);
    std::swap(header_size_, other.header_size_);
    std::swap(frame_count_, other.frame_count_);
    std::swap(reader_memory_size_, other.reader_memory_size_);
    std::swap(channel_count_, other.channel_count_);
    std::swap(sample_rate_, other.sample_rate_);
    return *this;
}

std::expected<VorbisFile, VorbisFailure>
VorbisFile::open(std::string_view bytes, const VorbisSetup& setup, std::span<std::byte> work,
                 const HostAllocator& allocator, rkau_memory_tag tag) noexcept {
    const std::expected<VorbisDecoder, VorbisFailure> decoder = VorbisDecoder::open(work, bytes);
    if (!decoder) {
        return std::unexpected(decoder.error());
    }
    // Walks over the file and calls `use(point)` for each seek point.
    const auto each_point = [&](const auto& use) noexcept {
        std::uint64_t frame = 0;
        std::uint64_t last_point = 0;
        std::size_t offset = decoder->header_size();
        for (;;) {
            SeekPoint point;
            point.offset = offset;
            const bool starts_page = frame - last_point >= min_point_distance &&
                                     rakit_audio_vorbis_get_place(decoder->state(), &point.sample,
                                                                  &point.previous_length) != 0;
            std::uint64_t frames = 0;
            if (!skip_packet(decoder->state(), bytes, offset, frames)) {
                return frame;
            }
            frame += frames;
            // A packet that gives no frames is a broken one.
            if (starts_page && frames > 0) {
                point.frame = frame;
                last_point = frame;
                use(point);
            }
        }
    };
    // Two walks: the first one counts, so that the points get memory of the
    // exact size once.
    VorbisFile file;
    file.frame_count_ = each_point([&file](const SeekPoint&) noexcept { ++file.point_count_; });
    const std::size_t state_size = aligned_state_size();
    file.allocator_ = allocator;
    file.tag_ = tag;
    file.unit_count_ = vorbis_memory_units(state_size + (file.point_count_ * sizeof(SeekPoint)));
    const std::expected<VorbisMemoryUnit*, Error> memory =
        allocator.allocate_array<VorbisMemoryUnit>(file.unit_count_, tag);
    if (!memory) {
        return no_memory(memory.error());
    }
    file.memory_ = *memory;
    file.bytes_ = bytes;
    file.header_size_ = decoder->header_size();
    file.channel_count_ = decoder->channel_count();
    file.sample_rate_ = decoder->sample_rate();
    decoder->restart();
    rakit_audio_vorbis_save(decoder->state(), file.memory_);
    rakit_audio_vorbis_share(file.memory_, setup.state());
    file.reader_memory_size_ = state_size + rakit_audio_vorbis_buffer_size(file.memory_);
    auto* next =
        reinterpret_cast<SeekPoint*>(reinterpret_cast<std::byte*>(file.memory_) + state_size);
    each_point([&next](const SeekPoint& point) noexcept { *next++ = point; });
    return file;
}

std::span<const VorbisFile::SeekPoint> VorbisFile::points() const noexcept {
    return {reinterpret_cast<const SeekPoint*>(reinterpret_cast<const std::byte*>(memory_) +
                                               aligned_state_size()),
            point_count_};
}

void VorbisReader::start(const VorbisFile& file, std::span<std::byte> memory) noexcept {
    file_ = &file;
    state_ = memory.data();
    buffers_ = memory.data() + aligned_state_size();
    go_to(nullptr);
}

void VorbisReader::go_to(const VorbisFile::SeekPoint* point) noexcept {
    rakit_audio_vorbis_attach(state_, file_->memory_, buffers_);
    offset_ = file_->header_size_;
    if (point != nullptr) {
        offset_ = point->offset;
        rakit_audio_vorbis_set_place(state_, point->sample, point->previous_length);
    }
}

bool VorbisReader::skip(std::uint64_t& frames) noexcept {
    return skip_packet(state_, file_->bytes_, offset_, frames);
}

VorbisPacket VorbisReader::next() noexcept {
    const std::string_view rest = file_->bytes_.substr(offset_);
    float** channels = nullptr;
    int frames = 0;
    int error = 0;
    const int used = rakit_audio_vorbis_decode(state_, unsigned_bytes(rest),
                                               clamp_size(rest.size()), &channels, &frames, &error);
    offset_ += static_cast<std::size_t>(std::max(used, 0));
    VorbisPacket packet;
    packet.bytes_used = static_cast<std::size_t>(std::max(used, 0));
    if (frames > 0 && channels != nullptr) {
        packet.frame_count = static_cast<std::uint32_t>(frames);
        packet.channels = channels;
    }
    return packet;
}

std::uint32_t VorbisReader::seek(std::uint64_t frame) noexcept {
    if (frame >= file_->frame_count_) {
        offset_ = file_->bytes_.size();
        return 0;
    }
    // The last point with the right samples at `frame`.
    const std::span<const VorbisFile::SeekPoint> points = file_->points();
    const auto after = std::ranges::upper_bound(points, frame, {}, &VorbisFile::SeekPoint::frame);
    const VorbisFile::SeekPoint* point = after == points.begin() ? nullptr : &*(after - 1);
    // The first packet from the start of the file gives no frames.
    std::uint64_t position = point == nullptr ? 0 : point->frame;
    // First find the packet that has the frame. Then go again, to decode the
    // packet before it: the two overlap.
    std::uint32_t packets_before = 0;
    std::uint64_t frames = 0;
    go_to(point);
    bool found = skip(frames);
    while (found) {
        ++packets_before;
        found = skip(frames);
        if (position + frames > frame) {
            break;
        }
        position += frames;
    }
    go_to(point);
    for (std::uint32_t packet = 1; packet < packets_before; ++packet) {
        static_cast<void>(skip(frames));
    }
    if (packets_before > 0) {
        static_cast<void>(next());
    }
    return static_cast<std::uint32_t>(frame - position);
}

} // namespace rakit::audio::codec
