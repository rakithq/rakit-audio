#include "codec/mp3_file.hpp"

#include "rkau_build_options.h"

#include "codec/mp3_dec.h"
#include "codec/mp3_frames.hpp"
#include "codec/wav.hpp"
#include "core/error.hpp"
#include "core/host_allocator.hpp"
#include "rakit_audio.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string_view>
#include <utility>

namespace rakit::audio::codec {

Mp3File::~Mp3File() {
    if (places_ != nullptr) {
        allocator_.deallocate_array(places_, place_count_, tag_);
    }
}

Mp3File::Mp3File(Mp3File&& other) noexcept : Mp3File() {
    *this = std::move(other);
}

Mp3File& Mp3File::operator=(Mp3File&& other) noexcept {
    std::swap(allocator_, other.allocator_);
    std::swap(tag_, other.tag_);
    std::swap(places_, other.places_);
    std::swap(place_count_, other.place_count_);
    std::swap(bytes_, other.bytes_);
    std::swap(packet_frames_, other.packet_frames_);
    std::swap(first_frame_, other.first_frame_);
    std::swap(frame_count_, other.frame_count_);
    std::swap(channel_count_, other.channel_count_);
    std::swap(sample_rate_, other.sample_rate_);
    return *this;
}

#if RKAU_MP3

namespace {

// The alignment of the parts of the reader memory.
constexpr std::size_t memory_alignment = 16;

constexpr std::string_view no_audio_message = "the file has no MP3 audio";

// The bytes of the tags in front of the audio.
std::size_t leading_tags_size(std::string_view bytes) noexcept {
    std::size_t offset = 0;
    for (;;) {
        const std::string_view rest = bytes.substr(offset);
        const std::uint64_t size = mp3_leading_tag_size(rest);
        if (size == 0 || size > rest.size()) {
            return offset;
        }
        offset += static_cast<std::size_t>(size);
    }
}

// `bytes` without the tags after the audio. A last frame that is cut would else
// end in them.
std::string_view without_trailing_tags(std::string_view bytes) noexcept {
    for (;;) {
        const std::uint64_t size = mp3_trailing_tag_size(bytes);
        if (size == 0 || size > bytes.size()) {
            return bytes;
        }
        bytes.remove_suffix(static_cast<std::size_t>(size));
    }
}

// The audio of a file: the bytes up to the tags at its end, and its first frame.
struct Mp3Audio {
    std::string_view bytes;
    std::size_t first = 0;
    RakitAudioMp3Header header{};
};

bool find_audio(std::string_view file, Mp3Audio& out) noexcept {
    out.bytes = without_trailing_tags(file);
    const std::size_t tags = leading_tags_size(out.bytes);
    out.first = find_first_mp3_frame(out.bytes, tags, true, out.header);
    if (tags > 0 && out.first != tags) {
        // The size of a tag is wrong: the audio can start before its end.
        constexpr std::size_t smallest_tag = 10;
        out.first = find_first_mp3_frame(out.bytes, smallest_tag, true, out.header);
    }
    return out.first != mp3_not_found;
}

std::size_t aligned_state_size() noexcept {
    return (rakit_audio_mp3_state_size() + memory_alignment - 1) / memory_alignment *
           memory_alignment;
}

} // namespace

bool is_mp3_file(std::string_view bytes) noexcept {
    if (bytes.starts_with("RIFF") || bytes.starts_with("OggS")) {
        return false;
    }
    Mp3Audio audio;
    return bytes.starts_with("ID3") || find_audio(bytes, audio);
}

bool starts_as_mp3(std::string_view bytes) noexcept {
    // The first frame, and the header after it.
    RakitAudioMp3Header first{};
    return bytes.starts_with("ID3") || mp3_leading_tag_size(bytes) > 0 ||
           (read_mp3_header(bytes, 0, first) &&
            next_mp3_step(bytes, false, first).kind == Mp3Step::Kind::frame);
}

std::expected<Mp3File, Mp3Failure> Mp3File::open(std::string_view bytes,
                                                 const HostAllocator& allocator,
                                                 rkau_memory_tag tag) noexcept {
    const auto no_audio = [] noexcept {
        return std::unexpected(
            Mp3Failure{.error = Error::invalid_file, .message = no_audio_message});
    };
    Mp3Audio audio;
    if (!find_audio(bytes, audio)) {
        return no_audio();
    }
    const Mp3EncoderHeader encoder =
        read_mp3_encoder_header(audio.bytes.substr(audio.first, audio.header.size), audio.header);
    const std::size_t start = audio.first + (encoder.found ? audio.header.size : 0);
    Mp3File file;
    file.bytes_ = audio.bytes;
    file.packet_frames_ = audio.header.frame_count;
    file.channel_count_ = audio.header.channel_count;
    file.sample_rate_ = audio.header.sample_rate;
    const auto each_place = [&](const auto& use) noexcept {
        Mp3LeadFinder leads(mp3_warm_up_frames(file.packet_frames_));
        bool follows = false;
        for (std::size_t offset = start; offset < audio.bytes.size();) {
            const std::string_view rest = audio.bytes.substr(offset);
            const Mp3Step step = next_mp3_step(rest, true, audio.header);
            std::size_t lead = 0;
            const bool is_frame = step.kind == Mp3Step::Kind::frame;
            if (is_frame &&
                leads.add(rest.substr(0, step.size), step.header, offset, follows, lead)) {
                // A lead is at most 9 frames of MPEG 1 or 257 small ones of MPEG
                // 2, which are about 10000 bytes.
                constexpr std::uint64_t offset_mask = (std::uint64_t{1} << 48U) - 1;
                constexpr std::uint64_t lead_mask = 0xFFFF;
                Place place;
                place.offset = offset & offset_mask;
                place.lead = lead & lead_mask;
                use(place);
            }
            follows = is_frame;
            offset += step.size;
        }
    };
    // Two walks: the first one counts, so that the table gets memory of the
    // exact size once.
    std::size_t place_count = 0;
    each_place([&place_count](const Place&) noexcept { ++place_count; });
    if (place_count == 0) {
        return no_audio();
    }
    const std::expected<Place*, Error> places = allocator.allocate_array<Place>(place_count, tag);
    if (!places) {
        return std::unexpected(Mp3Failure{.error = places.error(), .message = {}});
    }
    file.allocator_ = allocator;
    file.tag_ = tag;
    file.places_ = *places;
    file.place_count_ = place_count;
    Place* next = *places;
    each_place([&next](const Place& place) noexcept { *next++ = place; });

    file.frame_count_ = std::uint64_t{place_count} * file.packet_frames_;
    // The numbers are for the whole file: a file that lost its first or its last
    // frames has no silence there.
    const Mp3Silence silence =
        mp3_silence(encoder, file.frame_count_, file.places_[0].offset == start,
                    encoder.frame_count == 0 || encoder.frame_count == place_count);
    file.first_frame_ = silence.before;
    file.frame_count_ -= silence.before + silence.after;
    return file;
}

std::size_t Mp3Reader::memory_size() noexcept {
    return aligned_state_size() + (RAKIT_AUDIO_MP3_MAX_SAMPLES * sizeof(float));
}

void Mp3Reader::start(const Mp3File& file, std::span<std::byte> memory) noexcept {
    file_ = &file;
    state_ = memory.data();
    samples_ = reinterpret_cast<float*>(memory.data() + aligned_state_size());
    static_cast<void>(seek(0));
}

bool Mp3Reader::follows(std::size_t index) const noexcept {
    if (index == 0) {
        return false;
    }
    const std::size_t last = file_->places()[index - 1].offset;
    RakitAudioMp3Header header{};
    return read_mp3_header(file_->bytes_, last, header) &&
           last + header.size == file_->places()[index].offset;
}

void Mp3Reader::lead_in(std::size_t index) noexcept {
    rakit_audio_mp3_reset(state_);
    std::size_t first_warm = index;
    for (std::size_t count = mp3_warm_up_frames(file_->packet_frames_);
         count > 0 && follows(first_warm); --count) {
        --first_warm;
    }
    const Mp3File::Place& target = file_->places()[index];
    const std::size_t warm_offset = file_->places()[first_warm].offset;
    // The table has only whole frames that follow each other here.
    std::size_t offset = target.offset - target.lead;
    RakitAudioMp3Header header{};
    while (offset < target.offset && read_mp3_header(file_->bytes_, offset, header)) {
        const unsigned char* const frame = unsigned_bytes(file_->bytes_, offset);
        if (offset < warm_offset) {
            rakit_audio_mp3_feed(state_, frame, static_cast<int>(header.size));
        } else {
            static_cast<void>(
                rakit_audio_mp3_decode(state_, frame, static_cast<int>(header.size), samples_));
        }
        offset += header.size;
    }
}

Mp3Packet Mp3Reader::next() noexcept {
    const std::uint64_t packet_frames = file_->packet_frames_;
    const std::uint64_t first = index_ * packet_frames;
    const std::uint64_t end = file_->first_frame_ + file_->frame_count_;
    if (first >= end) {
        return {};
    }
    if (!decoded_before_ || !follows(index_)) {
        lead_in(index_);
    }
    const std::size_t offset = file_->places()[index_].offset;
    RakitAudioMp3Header header{};
    static_cast<void>(read_mp3_header(file_->bytes_, offset, header));
    const int decoded = rakit_audio_mp3_decode(state_, unsigned_bytes(file_->bytes_, offset),
                                               static_cast<int>(header.size), samples_);
    const std::uint32_t channels = file_->channel_count_;
    if (std::cmp_not_equal(decoded, file_->packet_frames_)) {
        // The load found that the frame gives sound, so this never happens. The
        // frames after it stay at their places if it ever does.
        std::fill_n(samples_, packet_frames * channels, 0.0F);
    }
    ++index_;
    decoded_before_ = true;
    // The sound starts and ends in the middle of a packet.
    const std::uint64_t skipped = std::max(file_->first_frame_, first) - first;
    return Mp3Packet{
        .samples = samples_ + (skipped * channels),
        .frame_count = static_cast<std::uint32_t>(std::min(packet_frames, end - first) - skipped),
    };
}

std::uint32_t Mp3Reader::seek(std::uint64_t frame) noexcept {
    decoded_before_ = false;
    if (frame >= file_->frame_count_) {
        index_ = file_->place_count_;
        return 0;
    }
    const std::uint64_t place = file_->first_frame_ + frame;
    index_ = static_cast<std::size_t>(place / file_->packet_frames_);
    return static_cast<std::uint32_t>(
        std::min<std::uint64_t>(place % file_->packet_frames_, frame));
}

std::expected<DecodedSound, Mp3Failure>
decode_mp3(std::string_view bytes, const HostAllocator& allocator, rkau_memory_tag tag) noexcept {
    const auto failure = [](Error error) noexcept {
        return std::unexpected(Mp3Failure{.error = error, .message = {}});
    };
    const std::expected<Mp3File, Mp3Failure> file =
        Mp3File::open(bytes, allocator, RKAU_MEMORY_TAG_TEMPORARY);
    if (!file) {
        return std::unexpected(file.error());
    }
    const std::uint32_t channels = file->channel_count();
    if (file->frame_count() > SIZE_MAX / channels) {
        return failure(Error::out_of_memory);
    }
    const auto frame_count = static_cast<std::size_t>(file->frame_count());
    if (frame_count == 0) {
        return DecodedSound(allocator, tag, nullptr, 0, channels, file->sample_rate());
    }
    const std::expected<float*, Error> samples =
        allocator.allocate_array<float>(frame_count * channels, tag);
    if (!samples) {
        return failure(samples.error());
    }
    DecodedSound sound(allocator, tag, *samples, frame_count, channels, file->sample_rate());
    const std::size_t memory_size = Mp3Reader::memory_size();
    const std::expected<void*, Error> memory =
        allocator.allocate_block(memory_size, memory_alignment, RKAU_MEMORY_TAG_TEMPORARY);
    if (!memory) {
        return failure(memory.error());
    }
    Mp3Reader reader;
    reader.start(*file, std::span(static_cast<std::byte*>(*memory), memory_size));
    std::size_t written = 0;
    for (Mp3Packet packet = reader.next(); packet.frame_count > 0; packet = reader.next()) {
        copy_safe_samples(packet.samples, std::size_t{packet.frame_count} * channels,
                          *samples + (written * channels));
        written += packet.frame_count;
    }
    allocator.deallocate_block(*memory, memory_size, memory_alignment, RKAU_MEMORY_TAG_TEMPORARY);
    return sound;
}

#else

// A build without the MP3 decoder: no file is an MP3 file, so nothing makes a
// reader.

bool is_mp3_file(std::string_view /*bytes*/) noexcept {
    return false;
}

bool starts_as_mp3(std::string_view /*bytes*/) noexcept {
    return false;
}

std::expected<Mp3File, Mp3Failure> Mp3File::open(std::string_view /*bytes*/,
                                                 const HostAllocator& /*allocator*/,
                                                 rkau_memory_tag /*tag*/) noexcept {
    return std::unexpected(Mp3Failure{});
}

std::size_t Mp3Reader::memory_size() noexcept {
    return 0;
}

void Mp3Reader::start(const Mp3File& file, std::span<std::byte> /*memory*/) noexcept {
    file_ = &file;
}

Mp3Packet Mp3Reader::next() noexcept {
    return {};
}

std::uint32_t Mp3Reader::seek(std::uint64_t /*frame*/) noexcept {
    return 0;
}

std::expected<DecodedSound, Mp3Failure> decode_mp3(std::string_view /*bytes*/,
                                                   const HostAllocator& /*allocator*/,
                                                   rkau_memory_tag /*tag*/) noexcept {
    return std::unexpected(Mp3Failure{});
}

#endif

} // namespace rakit::audio::codec
