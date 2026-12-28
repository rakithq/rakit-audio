#include "codec/mp3_stream.hpp"

#include "rkau_build_options.h"

#include "codec/mp3_dec.h"
#include "codec/mp3_frames.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <new>
#include <optional>
#include <span>
#include <string_view>

namespace rakit::audio::codec {

#if RKAU_MP3

namespace {

constexpr std::size_t memory_alignment = 16;

} // namespace

std::optional<Mp3Start> find_mp3_start(std::string_view bytes, std::size_t offset,
                                       bool last) noexcept {
    Mp3Start start;
    start.first = find_first_mp3_frame(bytes, offset, last, start.header);
    if (start.first == mp3_not_found) {
        return std::nullopt;
    }
    start.encoder =
        read_mp3_encoder_header(bytes.substr(start.first, start.header.size), start.header);
    start.audio = start.first + (start.encoder.found ? start.header.size : 0);
    Mp3Reservoir reservoir;
    std::uint64_t frame_count = 0;
    std::uint64_t frame_bytes = 0;
    start.one_bit_rate = true;
    for (std::size_t place = start.audio; place < bytes.size();) {
        const std::string_view rest = bytes.substr(place);
        const Mp3Step step = next_mp3_step(rest, last, start.header);
        if (step.kind == Mp3Step::Kind::need_more) {
            break;
        }
        place += step.size;
        if (step.kind == Mp3Step::Kind::junk) {
            reservoir.restart();
            continue;
        }
        if (frame_count == 0) {
            start.header = step.header;
        }
        std::size_t bytes_before = 0;
        const bool sounds = reservoir.add(rest.substr(0, step.size), step.header, bytes_before) ==
                            Mp3Reservoir::Sound::yes;
        start.sounds = start.sounds || (sounds && place == start.audio + step.size);
        start.packet_count += sounds ? 1 : 0;
        start.one_bit_rate =
            start.one_bit_rate && step.header.bits_per_second == start.header.bits_per_second;
        ++frame_count;
        frame_bytes += step.size;
    }
    if (frame_count > 0) {
        start.mean_size = static_cast<double>(frame_bytes) / static_cast<double>(frame_count);
    }
    return start;
}

std::size_t find_mp3_frame(std::string_view bytes, bool last,
                           const RakitAudioMp3Header& kind) noexcept {
    std::size_t offset = 0;
    for (;;) {
        RakitAudioMp3Header header{};
        offset = find_first_mp3_frame(bytes, offset, last, header);
        if (offset == mp3_not_found || (header.sample_rate == kind.sample_rate &&
                                        header.channel_count == kind.channel_count)) {
            return offset;
        }
        ++offset;
    }
}

std::uint64_t mp3_tag_before(std::string_view bytes) noexcept {
    return mp3_leading_tag_size(bytes);
}

std::uint64_t mp3_tag_after(std::string_view bytes) noexcept {
    return mp3_trailing_tag_size(bytes);
}

std::size_t Mp3StreamDecoder::state_size() noexcept {
    return (rakit_audio_mp3_state_size() + memory_alignment - 1) / memory_alignment *
           memory_alignment;
}

std::size_t Mp3StreamDecoder::memory_size() noexcept {
    return state_size() + (RAKIT_AUDIO_MP3_MAX_SAMPLES * sizeof(float));
}

void Mp3StreamDecoder::start(std::span<std::byte> memory,
                             const RakitAudioMp3Header& kind) noexcept {
    state_ = memory.data();
    samples_ = reinterpret_cast<float*>(memory.data() + state_size());
    kind_ = kind;
    restart();
}

Mp3StreamPacket Mp3StreamDecoder::step(std::string_view bytes, bool last,
                                       Mode mode) const noexcept {
    const Mp3Step step = next_mp3_step(bytes, last, kind_);
    Mp3StreamPacket packet{
        .bytes_used = step.size,
        .junk = step.kind == Mp3Step::Kind::junk,
        .samples = nullptr,
        .frame_count = 0,
        .bits_per_second = step.header.bits_per_second,
    };
    if (packet.junk && mode != Mode::peek) {
        restart();
    }
    if (step.kind != Mp3Step::Kind::frame) {
        return packet;
    }
    const unsigned char* const frame = unsigned_bytes(bytes, 0);
    const auto size = static_cast<int>(step.size);
    int count = 0;
    switch (mode) {
    case Mode::decode:
        count = rakit_audio_mp3_decode(state_, frame, size, samples_);
        packet.samples = samples_;
        break;
    case Mode::skip:
        count = rakit_audio_mp3_skip(state_, frame, size);
        break;
    case Mode::peek:
        count = rakit_audio_mp3_peek(state_, frame, size);
        break;
    }
    packet.frame_count = static_cast<std::uint32_t>(count);
    return packet;
}

Mp3StreamPacket Mp3StreamDecoder::next(std::string_view bytes, bool last) const noexcept {
    return step(bytes, last, Mode::decode);
}

Mp3StreamPacket Mp3StreamDecoder::skip(std::string_view bytes, bool last) const noexcept {
    return step(bytes, last, Mode::skip);
}

Mp3StreamPacket Mp3StreamDecoder::peek(std::string_view bytes, bool last) const noexcept {
    return step(bytes, last, Mode::peek);
}

void Mp3StreamDecoder::restart() const noexcept {
    rakit_audio_mp3_reset(state_);
}

void Mp3StreamDecoder::save(std::span<std::byte> state) const noexcept {
    std::copy_n(state_, state_size(), state.data());
}

void Mp3StreamDecoder::restore(std::span<const std::byte> state) const noexcept {
    std::copy_n(state.data(), state_size(), state_);
}

std::size_t Mp3PacketCounter::memory_size() noexcept {
    return sizeof(Mp3LeadFinder);
}

void Mp3PacketCounter::start(std::span<std::byte> memory,
                             const RakitAudioMp3Header& kind) noexcept {
    leads_ = ::new (memory.data()) Mp3LeadFinder(mp3_warm_up_frames(kind.frame_count));
    kind_ = kind;
    follows_ = false;
}

Mp3PacketCounter::Step Mp3PacketCounter::next(std::string_view bytes, bool last,
                                              std::uint64_t offset) noexcept {
    const Mp3Step step = next_mp3_step(bytes, last, kind_);
    Step result{.bytes_used = step.size, .sounds = false, .lead = 0};
    if (step.kind == Mp3Step::Kind::need_more) {
        return result;
    }
    const bool is_frame = step.kind == Mp3Step::Kind::frame;
    result.sounds = is_frame && leads_->add(bytes.substr(0, step.size), step.header, offset,
                                            follows_, result.lead);
    follows_ = is_frame;
    return result;
}

Mp3Silence mp3_stream_silence(const Mp3Start& start, std::uint64_t total, bool whole) noexcept {
    return mp3_silence(start.encoder, total, start.sounds, whole);
}

#else

// A build without the MP3 decoder: no file is an MP3 file, so nothing starts a
// decoder.

std::optional<Mp3Start> find_mp3_start(std::string_view /*bytes*/, std::size_t /*offset*/,
                                       bool /*last*/) noexcept {
    return std::nullopt;
}

std::size_t find_mp3_frame(std::string_view /*bytes*/, bool /*last*/,
                           const RakitAudioMp3Header& /*kind*/) noexcept {
    return mp3_not_found;
}

std::uint64_t mp3_tag_before(std::string_view /*bytes*/) noexcept {
    return 0;
}

std::uint64_t mp3_tag_after(std::string_view /*bytes*/) noexcept {
    return 0;
}

std::size_t Mp3StreamDecoder::state_size() noexcept {
    return 0;
}

std::size_t Mp3StreamDecoder::memory_size() noexcept {
    return 0;
}

void Mp3StreamDecoder::start(std::span<std::byte> /*memory*/,
                             const RakitAudioMp3Header& kind) noexcept {
    kind_ = kind;
}

Mp3StreamPacket Mp3StreamDecoder::next(std::string_view /*bytes*/, bool /*last*/) const noexcept {
    return {};
}

Mp3StreamPacket Mp3StreamDecoder::skip(std::string_view /*bytes*/, bool /*last*/) const noexcept {
    return {};
}

Mp3StreamPacket Mp3StreamDecoder::peek(std::string_view /*bytes*/, bool /*last*/) const noexcept {
    return {};
}

void Mp3StreamDecoder::restart() const noexcept {}

void Mp3StreamDecoder::save(std::span<std::byte> /*state*/) const noexcept {}

void Mp3StreamDecoder::restore(std::span<const std::byte> /*state*/) const noexcept {}

std::size_t Mp3PacketCounter::memory_size() noexcept {
    return 0;
}

void Mp3PacketCounter::start(std::span<std::byte> /*memory*/,
                             const RakitAudioMp3Header& kind) noexcept {
    kind_ = kind;
}

Mp3PacketCounter::Step Mp3PacketCounter::next(std::string_view /*bytes*/, bool /*last*/,
                                              std::uint64_t /*offset*/) noexcept {
    return {};
}

Mp3Silence mp3_stream_silence(const Mp3Start& /*start*/, std::uint64_t /*total*/,
                              bool /*whole*/) noexcept {
    return {};
}

#endif

} // namespace rakit::audio::codec
